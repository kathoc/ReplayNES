// C API implementation: thin, exception-safe wrapper over the C++ engine.
#include "replaynes/replaynes.h"

#include <cstdlib>
#include <cstring>
#include <exception>
#include <new>
#include <limits>
#include <string>
#include <vector>

#include "core/ICore.h"
#include "replaynes/product.h"
#if RN_PRODUCT_NES
#include "core/NestopiaCore.h"
#endif
#include "input/InputPipeline.h"
#include "persist/ProjectStore.h"
#include "render/OfflineRenderer.h"
#include "session/Session.h"
#include "testrom/TestCartridge.h"
#include "testrom/TestRom.h"
#include "util/Fs.h"
#include "util/Hash.h"
#include "video/FlashFilter.h"

static_assert(int(RN_ERR_CORE_MISMATCH) == int(rn::Err::CoreMismatch), "status codes must match");
static_assert(int(RN_ERR_END_OF_TAKE) == int(rn::Err::EndOfTake), "status codes must match");
static_assert(int(RN_ERR_DISCONTINUITY) == int(rn::Err::Discontinuity), "status codes must match");
static_assert(RN_PRACTICE_SLOTS == rn::kPracticeSlots, "practice slot count must match");
static_assert(int(RN_ERR_INTERNAL) == int(rn::Err::Internal), "status codes must match");
static_assert(RN_FPS_NUM == rn::kFpsNum && RN_FPS_DEN == rn::kFpsDen, "rate constants must match");

struct rn_session {
  std::unique_ptr<rn::Session> s;
  std::string projectDir;
};
struct rn_input {
  rn::InputPipeline p;
};
struct rn_renderer {
  std::unique_ptr<rn::OfflineRenderer> r;
};
struct rn_flash_filter {
  rn::FlashFilter f;
  std::vector<uint32_t> packed;
};

namespace {
thread_local std::string tlError;

rn_status fail(const rn::Status& st) {
  tlError = std::string(rn::errName(st.code)) + ": " + st.message;
  return rn_status(int(st.code));
}
rn_status ret(const rn::Status& st) {
  if (st.ok()) return RN_OK;
  return fail(st);
}
rn_status invalid(const char* m) { return fail(rn::Error(rn::Err::InvalidArg, m)); }

template <typename F>
rn_status guard(F&& f) {
  try {
    return f();
  } catch (const std::bad_alloc&) {
    return fail(rn::Error(rn::Err::Internal, "out of memory"));
  } catch (const std::exception& e) {
    return fail(rn::Error(rn::Err::Internal, e.what()));
  } catch (...) {
    return fail(rn::Error(rn::Err::Internal, "unknown exception"));
  }
}

rn::SessionOptions toOptions(const rn_session_options* o) {
  rn::SessionOptions so;
  if (!o) return so;
  so.core = static_cast<rn::CoreKind>(o->core);
  if (o->dense_interval) so.checkpoints.denseInterval = o->dense_interval;
  if (o->dense_capacity) so.checkpoints.denseCapacity = o->dense_capacity;
  if (o->sparse_interval) so.checkpoints.sparseInterval = o->sparse_interval;
  so.dropCorruptStates = (o->open_flags & RN_OPEN_DROP_CORRUPT_STATES) != 0;
  so.dropCorruptPractice = (o->open_flags & RN_OPEN_DROP_CORRUPT_PRACTICE) != 0;
  so.live = (o->open_flags & RN_OPEN_LIVE) != 0;
  so.deferCheckpoints = o->defer_checkpoints != 0;
  return so;
}

char* dupString(const std::string& s) {
  char* p = static_cast<char*>(std::malloc(s.size() + 1));
  if (!p) throw std::bad_alloc();
  std::memcpy(p, s.c_str(), s.size() + 1);
  return p;
}

rn_mode toCMode(rn::Mode m) {
  return m == rn::Mode::Live ? RN_MODE_LIVE : m == rn::Mode::Replay ? RN_MODE_REPLAY : m == rn::Mode::Practice ? RN_MODE_PRACTICE : RN_MODE_RECORD;
}
template <class Src>
rn_status videoIndices(const Src* src, rn_video_indices_info* out) {
  if (!src || !out) return invalid("null argument");
  uint32_t phase = 0;
  uint64_t frame = 0;
  const uint16_t* codes = src->videoCodes(&phase, &frame);
  if (!codes) {
    *out = rn_video_indices_info{nullptr, 0, 0};
    return fail(rn::Error(rn::Err::UnsupportedFormat, "this core does not expose raw PPU output"));
  }
  *out = rn_video_indices_info{codes, phase, frame};
  return RN_OK;
}
}  // namespace

extern "C" {

const char* rn_core_name(rn_core_kind kind) { return rn::coreName(static_cast<rn::CoreKind>(kind)); }
int rn_core_available(rn_core_kind kind) { return rn::coreAvailable(static_cast<rn::CoreKind>(kind)) ? 1 : 0; }
uint32_t rn_core_capabilities(rn_core_kind kind) { return rn::coreCapabilities(static_cast<rn::CoreKind>(kind)); }
rn_core_kind rn_session_core_kind(const rn_session* s) {
  return s ? static_cast<rn_core_kind>(s->s->coreKind()) : static_cast<rn_core_kind>(-1);
}

const char* rn_version(void) { return RN_PRODUCT_VERSION; }
const char* rn_core_compat_id(void) {
#if RN_PRODUCT_NES
  static const std::string id = rn::NestopiaCore::staticCompatId();
  return id.c_str();
#else
  return "";
#endif
}
const char* rn_core_build_id(void) {
#if RN_PRODUCT_NES
  static const std::string id = rn::NestopiaCore().buildId();
  return id.c_str();
#else
  return "";
#endif
}
const char* rn_last_error(void) { return tlError.c_str(); }
const char* rn_status_name(rn_status s) { return rn::errName(rn::Err(int(s))); }
void rn_string_free(char* s) { std::free(s); }
uint64_t rn_audio_samples_before(uint64_t frame) { return rn::audioSamplesBefore(frame); }
uint32_t rn_audio_samples_for_frame(uint64_t frame) { return rn::audioSamplesForFrame(frame); }

rn_status rn_sha256_file(const char* path, char out_hex[65]) {
  return guard([&] {
    if (!path || !out_hex) return invalid("null argument");
    std::vector<uint8_t> b;
    rn::Status st = rn::fs::readFile(path, b);
    if (!st.ok()) return fail(st);
    std::string h = rn::Sha256::hex(b.data(), b.size());
    std::memcpy(out_hex, h.c_str(), 65);
    return RN_OK;
  });
}

rn_status rn_write_test_rom(const char* path) {
  return guard([&] {
    if (!path) return invalid("null path");
    std::vector<uint8_t> rom = rn::buildTestRom();
    return ret(rn::fs::writeFileAtomic(path, rom.data(), rom.size()));
  });
}

rn_status rn_write_test_cartridge(const char* path) {
  return guard([&] {
    if (!path) return invalid("null path");
    std::vector<uint8_t> rom = rn::buildTestCartridge();
    return ret(rn::fs::writeFileAtomic(path, rom.data(), rom.size()));
  });
}

// ------------------------------------------------------------------ session
void rn_session_options_init(rn_session_options* o) {
  if (!o) return;
  std::memset(o, 0, sizeof *o);
  o->struct_size = sizeof *o;
  o->core = static_cast<rn_core_kind>(rn::defaultCoreKind());
  o->dense_interval = 30;
  o->dense_capacity = 1200;
  o->sparse_interval = 600;
}

rn_status rn_session_new(const char* rom_path, const char* project_dir, const rn_session_options* opt,
                         rn_session** out) {
  return guard([&] {
    if (!rom_path || !out) return invalid("null argument");
    *out = nullptr;
    std::vector<uint8_t> rom;
    rn::Status st = rn::fs::readFile(rom_path, rom);
    if (!st.ok()) return fail(st.code == rn::Err::NotFound ? rn::Error(rn::Err::RomNotFound, st.message) : st);
    std::unique_ptr<rn::Session> s;
    st = rn::Session::create(std::move(rom), rom_path, toOptions(opt), s);
    if (!st.ok()) return fail(st);
    if (project_dir && *project_dir) {
      st = s->saveAs(project_dir);
      if (!st.ok()) return fail(st);
    }
    *out = new rn_session{std::move(s), {}};
    (*out)->projectDir = (*out)->s->projectDir();
    return RN_OK;
  });
}

rn_status rn_session_open(const char* project_dir, const char* rom_override, const rn_session_options* opt,
                          rn_session** out) {
  return guard([&] {
    if (!project_dir || !out) return invalid("null argument");
    *out = nullptr;
    std::unique_ptr<rn::Session> s;
    rn::Status st = rn::ProjectStore::open(project_dir, rom_override ? rom_override : "", toOptions(opt), s);
    if (!st.ok()) return fail(st);
    *out = new rn_session{std::move(s), {}};
    (*out)->projectDir = (*out)->s->projectDir();
    return RN_OK;
  });
}

void rn_session_close(rn_session* s) { delete s; }

rn_status rn_session_save(rn_session* s) {
  return guard([&] { return s ? ret(s->s->save()) : invalid("null session"); });
}
rn_status rn_session_autosave(rn_session* s) {
  return guard([&] { return s ? ret(s->s->autosave(true)) : invalid("null session"); });
}
rn_status rn_session_autosave_background(rn_session* s) {
  return guard([&] { return s ? ret(s->s->autosave(false)) : invalid("null session"); });
}
rn_status rn_session_reset(rn_session* s, int keep_practice_slots) {
  return guard([&] { return s ? ret(s->s->reset(keep_practice_slots != 0)) : invalid("null session"); });
}
rn_status rn_session_save_as(rn_session* s, const char* dir) {
  return guard([&] {
    if (!s || !dir) return invalid("null argument");
    rn_status r = ret(s->s->saveAs(dir));
    if (r == RN_OK) s->projectDir = s->s->projectDir();
    return r;
  });
}
int rn_session_recovered(const rn_session* s) { return s && s->s->recovered() ? 1 : 0; }
int rn_session_has_unsaved_changes(const rn_session* s) { return s && s->s->unsavedChanges() ? 1 : 0; }
const char* rn_session_rom_sha256(const rn_session* s) { return s ? s->s->romSha256().c_str() : ""; }
const char* rn_session_rom_path(const rn_session* s) { return s ? s->s->romPath().c_str() : ""; }
const char* rn_session_project_dir(const rn_session* s) { return s ? s->projectDir.c_str() : ""; }

rn_status rn_project_manifest_json(const char* project_dir, char** out_json) {
  return guard([&] {
    if (!project_dir || !out_json) return invalid("null argument");
    std::string j;
    rn::Status st = rn::ProjectStore::readManifest(project_dir, j);
    if (!st.ok()) return fail(st);
    *out_json = dupString(j);
    return RN_OK;
  });
}

// ------------------------------------------------------------------ play
rn_status rn_set_mode(rn_session* s, rn_mode mode) {
  return guard([&] {
    if (!s) return invalid("null session");
    if (mode != RN_MODE_RECORD && mode != RN_MODE_REPLAY && mode != RN_MODE_PRACTICE && mode != RN_MODE_LIVE) return invalid("bad mode");
    rn::Mode m = mode == RN_MODE_LIVE ? rn::Mode::Live : mode == RN_MODE_REPLAY ? rn::Mode::Replay : mode == RN_MODE_PRACTICE ? rn::Mode::Practice : rn::Mode::Record;
    return ret(s->s->setMode(m));
  });
}
rn_mode rn_get_mode(const rn_session* s) { return s ? toCMode(s->s->mode()) : RN_MODE_RECORD; }

static rn::InputRecord fromC(const rn_input_record& c) {
  rn::InputRecord r;
  for (size_t i = 0; i < rn::kInputRecordBytes; ++i) r.setByte(i, c.bytes[i]);
  return r;
}
static void toC(const rn::InputRecord& r, rn_input_record& c) {
  for (size_t i = 0; i < rn::kInputRecordBytes; ++i) c.bytes[i] = r.byte(i);
}
static_assert(RN_INPUT_RECORD_BYTES == rn::kInputRecordBytes, "input record sizes must match");

static rn_status stepWith(rn_session* s, const rn::InputRecord& in, rn_step_info* info) {
    rn::StepInfo si;
    rn::Status st = s->s->stepInput(in, &si);
    if (!st.ok()) return fail(st);
    if (info) {
      info->frame = si.frame;
      info->mode = toCMode(si.mode);
      info->branched = si.branched;
      info->end_of_take = si.endOfTake;
      info->p1 = si.applied.p1;
      info->p2 = si.applied.p2;
      info->events = si.applied.events;
      info->take_id = si.take;
      toC(si.applied, info->applied_record);
    }
    return RN_OK;
}

rn_status rn_step(rn_session* s, uint8_t p1, uint8_t p2, uint8_t events, rn_step_info* info) {
  return guard([&] { return s ? stepWith(s, rn::InputRecord{p1, p2, events}, info) : invalid("null session"); });
}
rn_status rn_step_record(rn_session* s, const rn_input_record* in, rn_step_info* info) {
  return guard([&] { return s && in ? stepWith(s, fromC(*in), info) : invalid("null argument"); });
}
char* rn_session_input_layout_json(const rn_session* s) {
  if (!s) return nullptr;
  try {
    return dupString(s->s->inputLayout().toJson(true));
  } catch (...) {
    return nullptr;
  }
}

const uint32_t* rn_video(const rn_session* s) { return s ? s->s->video() : nullptr; }
rn_status rn_video_indices(const rn_session* s, rn_video_indices_info* out) {
  return guard([&] { return videoIndices(s ? s->s.get() : nullptr, out); });
}
static void mediaToC(const rn::MediaInfo& m, rn_media_info* out) {
  *out = rn_media_info{m.maxWidth, m.maxHeight, m.fpsNum, m.fpsDen, m.audioChannels,
                       m.pixelAspectNum, m.pixelAspectDen, m.rotation};
}
static rn_status frameToC(const rn::VideoFrame& v, rn_video_frame_info* out) {
  if (!v.pixels) return fail(rn::Error(rn::Err::NotFound, "no picture yet"));
  *out = rn_video_frame_info{v.pixels, v.width, v.height, v.stride};
  return RN_OK;
}
rn_status rn_session_media_info(const rn_session* s, rn_media_info* out) {
  return guard([&] {
    if (!s || !out) return invalid("null argument");
    mediaToC(s->s->mediaInfo(), out);
    return RN_OK;
  });
}
rn_status rn_session_video_frame(const rn_session* s, rn_video_frame_info* out) {
  return guard([&] { return s && out ? frameToC(s->s->videoFrame(), out) : invalid("null argument"); });
}
uint64_t rn_session_samples_before(const rn_session* s, uint64_t frame) { return s ? s->s->samplesBefore(frame) : 0; }

const int16_t* rn_audio(const rn_session* s, size_t* count) {
  size_t n = 0;
  const int16_t* a = s ? s->s->audio(&n) : nullptr;
  if (count) *count = n;
  return a;
}
uint64_t rn_frame(const rn_session* s) { return s ? s->s->frame() : 0; }
uint64_t rn_take_length(const rn_session* s) { return s ? s->s->takeLength() : 0; }
rn_status rn_take_input_hashes(const rn_session* s, const uint64_t* frames, size_t count, uint64_t* out) {
  return guard([&] {
    if (!s || (count && (!frames || !out))) return invalid("null argument");
    const rn::Timeline& tl = s->s->timeline();
    const uint64_t length = s->s->takeLength();
    uint64_t h = 1469598103934665603ull, f = 0;  // FNV-1a 64 over every record byte, in frame order
    for (size_t i = 0; i < count; ++i) {
      if (i && frames[i] < frames[i - 1]) return invalid("frames not ascending");
      if (frames[i] > length) {
        out[i] = 0;
        continue;
      }
      for (; f < frames[i]; ++f) {
        const rn::InputRecord* r = tl.recordAt(f);
        if (!r) return invalid("no input record");
        for (size_t b = 0; b < rn::kInputRecordBytes; ++b) h = (h ^ r->byte(b)) * 1099511628211ull;
      }
      out[i] = h;
    }
    return RN_OK;
  });
}
rn_status rn_seek(rn_session* s, uint64_t frame) {
  return guard([&] { return s ? ret(s->s->seek(frame)) : invalid("null session"); });
}
rn_status rn_rewind(rn_session* s, uint64_t n) {
  return guard([&] { return s ? ret(s->s->rewind(n)) : invalid("null session"); });
}
rn_status rn_session_idle_work(rn_session* s, uint32_t budget_frames) {
  return guard([&] { return s ? ret(s->s->idleWork(budget_frames)) : invalid("null session"); });
}
rn_status rn_session_checkpoint_work(rn_session* s) {
  return guard([&] {
    if (!s) return invalid("null session");
    s->s->checkpointWork();
    return ret(rn::Status::Ok());
  });
}
uint64_t rn_state_hash(rn_session* s) { return s ? s->s->stateHash() : 0; }
uint64_t rn_video_hash(const rn_session* s) { return s ? s->s->videoHash() : 0; }
uint64_t rn_audio_hash(const rn_session* s) { return s ? s->s->audioHash() : 0; }

// ------------------------------------------------------------------ bookmarks
rn_status rn_bookmark_add(rn_session* s, const char* name, uint64_t* out_id) {
  return guard([&] { return s ? ret(s->s->bookmarkAdd(name ? name : "", out_id)) : invalid("null session"); });
}
rn_status rn_bookmark_remove(rn_session* s, uint64_t id) {
  return guard([&] { return s ? ret(s->s->bookmarkRemove(id)) : invalid("null session"); });
}
rn_status rn_bookmark_rename(rn_session* s, uint64_t id, const char* name) {
  return guard([&] { return s ? ret(s->s->bookmarkRename(id, name ? name : "")) : invalid("null session"); });
}
size_t rn_bookmark_count(const rn_session* s) { return s ? s->s->bookmarks().size() : 0; }
rn_status rn_bookmark_get(const rn_session* s, size_t index, rn_bookmark_info* out) {
  if (!s || !out) return invalid("null argument");
  const auto& v = s->s->bookmarks();
  if (index >= v.size()) return fail(rn::Error(rn::Err::OutOfRange, "bookmark index out of range"));
  const rn::Bookmark& b = v[index];
  out->id = b.id;
  out->frame = b.frame;
  out->take_id = b.owner;
  out->name = b.name.c_str();
  out->on_active_take = s->s->bookmarkOnActiveTake(b) ? 1 : 0;
  return RN_OK;
}
rn_status rn_bookmark_goto(rn_session* s, uint64_t id) {
  return guard([&] { return s ? ret(s->s->bookmarkGoto(id)) : invalid("null session"); });
}

// ------------------------------------------------------------------ practice
rn_status rn_practice_set_a(rn_session* s, uint32_t slot) {
  return guard([&] { return s ? ret(s->s->practiceSetA(slot < 1024 ? int(slot) : -1)) : invalid("null session"); });
}
rn_status rn_practice_set_b(rn_session* s, uint32_t slot) {
  return guard([&] { return s ? ret(s->s->practiceSetB(slot < 1024 ? int(slot) : -1)) : invalid("null session"); });
}
rn_status rn_practice_set_range(rn_session* s, uint32_t slot, uint64_t a_frame, uint64_t b_frame) {
  return guard([&] {
    return s ? ret(s->s->practiceSetRange(slot < 1024 ? int(slot) : -1, a_frame, b_frame)) : invalid("null session");
  });
}
rn_status rn_practice_goto_a(rn_session* s, uint32_t slot) {
  return guard([&] { return s ? ret(s->s->practiceGotoA(slot < 1024 ? int(slot) : -1)) : invalid("null session"); });
}
rn_status rn_practice_slot_get(const rn_session* s, uint32_t slot, rn_practice_slot_info* out) {
  if (!s || !out) return invalid("null argument");
  const rn::PracticeSlot* p = s->s->practiceSlot(slot < 1024 ? int(slot) : -1);
  if (!p) return fail(rn::Error(rn::Err::OutOfRange, "practice slot out of range"));
  std::memset(out, 0, sizeof *out);
  out->name = p->used ? p->name.c_str() : "";
  if (!p->used) return RN_OK;
  out->has_a = 1;
  out->has_b = p->hasB ? 1 : 0;
  out->length_frames = p->hasB ? p->length : 0;
  out->has_take_frame = p->hasTakeFrame ? 1 : 0;
  out->take_frame = p->takeFrame;
  out->take_id = p->takeId;
  out->created_seq = p->createdSeq;
  out->updated_seq = p->updatedSeq;
  out->b_settable = s->s->practiceBSettable(int(slot)) ? 1 : 0;
  return RN_OK;
}
rn_status rn_practice_slot_rename(rn_session* s, uint32_t slot, const char* name) {
  return guard([&] {
    return s ? ret(s->s->practiceRename(slot < 1024 ? int(slot) : -1, name ? name : "")) : invalid("null session");
  });
}
rn_status rn_practice_slot_clear(rn_session* s, uint32_t slot) {
  return guard([&] { return s ? ret(s->s->practiceClear(slot < 1024 ? int(slot) : -1)) : invalid("null session"); });
}
uint64_t rn_practice_frame(const rn_session* s) { return s ? s->s->practiceCounter() : 0; }
rn_status rn_practice_get_status(const rn_session* s, rn_practice_status* out) {
  if (!s || !out) return invalid("null argument");
  rn::PracticeStatus ps = s->s->practiceStatus();
  out->active = ps.active ? 1 : 0;
  out->anchor_slot = ps.anchorSlot;
  out->counter = ps.counter;
  out->return_frame = ps.returnFrame;
  out->rewind_available = ps.rewindAvailable;
  return RN_OK;
}
uint32_t rn_practice_dropped_slots(const rn_session* s) { return s ? s->s->droppedPracticeSlots() : 0; }

// ------------------------------------------------------------------ takes
size_t rn_take_count(const rn_session* s) { return s ? s->s->timeline().segments().size() : 0; }
rn_status rn_take_get(const rn_session* s, size_t index, rn_take_info* out) {
  return guard([&] {
    if (!s || !out) return invalid("null argument");
    const auto& segs = s->s->timeline().segments();
    if (index >= segs.size()) return fail(rn::Error(rn::Err::OutOfRange, "take index out of range"));
    auto it = segs.begin();
    std::advance(it, ptrdiff_t(index));
    const rn::Segment& g = it->second;
    out->id = g.id;
    out->parent_id = g.parent;
    out->branch_frame = g.start;
    out->length = g.end();
    out->created_seq = g.createdSeq;
    out->is_active = g.id == s->s->activeTake();
    out->child_count = uint32_t(s->s->timeline().childCount(g.id));
    return RN_OK;
  });
}
uint64_t rn_active_take(const rn_session* s) { return s ? s->s->activeTake() : 0; }
rn_status rn_take_activate(rn_session* s, uint64_t id) {
  return guard([&] { return s ? ret(s->s->activateTake(id)) : invalid("null session"); });
}
rn_status rn_undo_take_switch(rn_session* s) {
  return guard([&] { return s ? ret(s->s->undoTakeSwitch()) : invalid("null session"); });
}
size_t rn_undo_depth(const rn_session* s) { return s ? s->s->undoDepth() : 0; }
rn_status rn_take_discard(rn_session* s, uint64_t id) {
  return guard([&] { return s ? ret(s->s->discardTake(id)) : invalid("null session"); });
}
rn_status rn_take_truncate(rn_session* s) {
  return guard([&] { return s ? ret(s->s->truncateTake()) : invalid("null session"); });
}

// ------------------------------------------------------------------ input
rn_input* rn_input_new(void) {
  try {
    return new rn_input();
  } catch (...) {
    return nullptr;
  }
}
void rn_input_free(rn_input* in) { delete in; }
rn_status rn_input_bind(rn_input* in, const char* id, const char* action) {
  return guard([&] { return in && id && action ? ret(in->p.bind(id, action)) : invalid("null argument"); });
}
rn_status rn_input_unbind(rn_input* in, const char* id, const char* action) {
  return guard([&] { return in && id ? ret(in->p.unbind(id, action ? action : "")) : invalid("null argument"); });
}
void rn_input_clear_bindings(rn_input* in) { if (in) in->p.clearBindings(); }
rn_status rn_input_load_json(rn_input* in, const char* json) {
  return guard([&] { return in && json ? ret(in->p.fromJson(json)) : invalid("null argument"); });
}
char* rn_input_save_json(const rn_input* in) {
  if (!in) return nullptr;
  try {
    return dupString(in->p.toJson());
  } catch (...) {
    return nullptr;
  }
}
rn_status rn_input_set_turbo(rn_input* in, uint32_t period, uint32_t duty) {
  return guard([&] { return in ? ret(in->p.setTurbo(period, duty)) : invalid("null input"); });
}
rn_status rn_input_set_layout_json(rn_input* in, const char* json) {
  return guard([&] {
    if (!in) return invalid("null input");
    rn::InputLayout layout = rn::InputLayout::nes();
    if (json) {
      rn::Status st = rn::InputLayout::fromJson(json, layout);
      if (!st.ok()) return fail(st);
    }
    return ret(in->p.setLayout(layout));
  });
}
rn_status rn_input_set_button_turbo(rn_input* in, const char* button, uint32_t period, uint32_t duty) {
  return guard([&] { return in && button ? ret(in->p.setButtonTurbo(button, period, duty)) : invalid("null argument"); });
}
void rn_input_set_axis_value(rn_input* in, const char* source, float value) {
  if (!in || !source) return;
  try { in->p.setAxisValue(source, value); } catch (...) {}
}
void rn_input_sample_record(rn_input* in, uint64_t frame, rn_input_record* out) {
  if (!out) return;
  rn::InputRecord r;
  if (in) {
    try { in->p.sampleRecord(frame, r); } catch (...) {}
  }
  toC(r, *out);
}
rn_status rn_input_set_socd(rn_input* in, rn_socd policy) {
  if (!in) return invalid("null input");
  if (policy != RN_SOCD_NEUTRAL && policy != RN_SOCD_LAST_WINS && policy != RN_SOCD_ALLOW) return invalid("bad policy");
  in->p.setSocd(rn::Socd(int(policy)));
  return RN_OK;
}
rn_status rn_input_set_setting(rn_input* in, const char* key, double value) {
  return guard([&] { return in && key ? ret(in->p.setSetting(key, value)) : invalid("null input"); });
}
double rn_input_get_setting(const rn_input* in, const char* key, double fallback) {
  if (!in || !key) return fallback;
  try { return in->p.setting(key, fallback); } catch (...) { return fallback; }
}
rn_status rn_input_set_analog_threshold(rn_input* in, float t) {
  return guard([&] { return in ? ret(in->p.setAnalogThreshold(t)) : invalid("null input"); });
}
void rn_input_set_pressed(rn_input* in, const char* id, int pressed) {
  if (!in || !id) return;
  try { in->p.setPressed(id, pressed != 0); } catch (...) {}
}
void rn_input_set_axis(rn_input* in, const char* id, float x, float y) {
  if (!in || !id) return;
  try { in->p.setAxis(id, x, y); } catch (...) {}
}
void rn_input_release_prefix(rn_input* in, const char* prefix) {
  if (!in || !prefix) return;
  try { in->p.releasePrefix(prefix); } catch (...) {}
}
void rn_input_release_all(rn_input* in) { if (in) in->p.releaseAll(); }
void rn_input_sample_game(rn_input* in, uint64_t frame, uint8_t* p1, uint8_t* p2) {
  uint8_t a = 0, b = 0;
  if (in) {
    try { in->p.sampleGame(frame, a, b); } catch (...) {}
  }
  if (p1) *p1 = a;
  if (p2) *p2 = b;
}
void rn_input_poll_hotkeys(rn_input* in, uint32_t* edges, uint32_t* held) {
  uint32_t e = 0, h = 0;
  if (in) {
    try { in->p.pollHotkeys(e, h); } catch (...) {}
  }
  if (edges) *edges = e;
  if (held) *held = h;
}

// ------------------------------------------------------------------ renderer
rn_status rn_renderer_new(rn_session* s, uint64_t start, uint64_t end, rn_renderer** out) {
  return guard([&] {
    if (!s || !out) return invalid("null argument");
    *out = nullptr;
    std::unique_ptr<rn::OfflineRenderer> r;
    rn::Status st = rn::OfflineRenderer::create(*s->s, start, end, r);
    if (!st.ok()) return fail(st);
    *out = new rn_renderer{std::move(r)};
    return RN_OK;
  });
}
uint64_t rn_renderer_total_frames(const rn_renderer* r) { return r ? r->r->totalFrames() : 0; }
uint64_t rn_renderer_frames_done(const rn_renderer* r) { return r ? r->r->framesDone() : 0; }
rn_status rn_renderer_next(rn_renderer* r, const uint32_t** video, const int16_t** audio, size_t* n,
                           uint64_t* frame) {
  return guard([&] {
    if (!r) return invalid("null renderer");
    rn::Status st = r->r->next(video, audio, n, frame);
    if (st.code == rn::Err::EndOfTake) return RN_ERR_END_OF_TAKE;  // normal completion, not an error message
    return ret(st);
  });
}
rn_status rn_renderer_video_indices(const rn_renderer* r, rn_video_indices_info* out) {
  return guard([&] { return videoIndices(r ? r->r.get() : nullptr, out); });
}
uint64_t rn_renderer_hash(const rn_renderer* r) { return r ? r->r->hash() : 0; }
rn_status rn_renderer_media_info(const rn_renderer* r, rn_media_info* out) {
  return guard([&] {
    if (!r || !out) return invalid("null argument");
    mediaToC(r->r->mediaInfo(), out);
    return RN_OK;
  });
}
rn_status rn_renderer_video_frame(const rn_renderer* r, rn_video_frame_info* out) {
  return guard([&] { return r && out ? frameToC(r->r->videoFrame(), out) : invalid("null argument"); });
}
void rn_renderer_free(rn_renderer* r) { delete r; }

// ------------------------------------------------------------------ flash reduction
static bool validFlashLevel(rn_flash_level l) { return int(l) >= RN_FLASH_OFF && int(l) <= RN_FLASH_HIGH; }

rn_flash_filter* rn_flash_filter_new(rn_flash_level level) {
  return rn_flash_filter_new_sized(level, 256, 240);
}
rn_flash_filter* rn_flash_filter_new_sized(rn_flash_level level, uint32_t width, uint32_t height) {
  if (!validFlashLevel(level) || !rn::FlashFilter::validSize(width, height)) {
    invalid("invalid flash reduction level or picture size");
    return nullptr;
  }
  try {
    return new rn_flash_filter{rn::FlashFilter(rn::FlashLevel(int(level)), width, height), {}};
  } catch (...) {
    fail(rn::Error(rn::Err::Internal, "out of memory"));
    return nullptr;
  }
}
rn_status rn_flash_filter_set_size(rn_flash_filter* f, uint32_t width, uint32_t height) {
  return guard([&] {
    if (!f || !rn::FlashFilter::validSize(width, height)) return invalid("invalid filter or picture size");
    f->f.setSize(width, height);
    f->packed.clear();
    return RN_OK;
  });
}
void rn_flash_filter_free(rn_flash_filter* f) { delete f; }
void rn_flash_filter_reset(rn_flash_filter* f) {
  if (f) f->f.reset();
}
rn_status rn_flash_filter_set_level(rn_flash_filter* f, rn_flash_level level) {
  if (!f) return invalid("null filter");
  if (!validFlashLevel(level)) return invalid("invalid flash reduction level");
  f->f.setLevel(rn::FlashLevel(int(level)));
  return RN_OK;
}
rn_flash_level rn_flash_filter_get_level(const rn_flash_filter* f) {
  return f ? rn_flash_level(int(f->f.level())) : RN_FLASH_OFF;
}
static void fillFlashInfo(const rn::FlashFrameInfo& r, rn_flash_info* info) {
  if (!info) return;
  info->altered = r.altered ? 1 : 0;
  info->altered_blocks = uint32_t(r.alteredBlocks);
  info->event_area_permille = uint32_t(r.eventAreaPermille);
  info->large_area = r.largeArea ? 1 : 0;
}
rn_status rn_flash_filter_process(rn_flash_filter* f, const uint32_t* in, uint32_t* out, rn_flash_info* info) {
  return guard([&] {
    if (!f || !in || !out) return invalid("null argument");
    if (f->f.width() != 256 || f->f.height() != 240) return invalid("legacy flash API requires 256x240");
    fillFlashInfo(f->f.process(in, out), info);
    return RN_OK;
  });
}
rn_status rn_flash_filter_process_frame(rn_flash_filter* f, const rn_video_frame_info* in,
                                       uint32_t* out, rn_flash_info* info) {
  return guard([&] {
    if (!f || !in || !in->pixels || !out) return invalid("null argument");
    if (in->width != f->f.width() || in->height != f->f.height() || in->stride < in->width)
      return invalid("invalid flash frame dimensions or stride");
    const uint64_t span = uint64_t(in->height - 1) * in->stride + in->width;
    if (span > uint64_t(std::numeric_limits<std::ptrdiff_t>::max()) / sizeof(uint32_t))
      return invalid("flash frame stride overflows address range");
    const uint32_t* pixels = in->pixels;
    if (in->stride != in->width) {
      f->packed.resize(size_t(in->width) * in->height);
      for (uint32_t y = 0; y < in->height; ++y)
        std::memcpy(f->packed.data() + size_t(y) * in->width,
                    in->pixels + size_t(y) * in->stride, size_t(in->width) * sizeof(uint32_t));
      pixels = f->packed.data();
    }
    fillFlashInfo(f->f.process(pixels, out), info);
    return RN_OK;
  });
}
rn_status rn_flash_filter_process_codes(rn_flash_filter* f, const uint32_t* in, uint32_t* out, const uint16_t* codes_in,
                                        uint16_t* codes_out, rn_flash_info* info, int* codes_ok) {
  return guard([&] {
    if (!f || !in || !out || !codes_in || !codes_out) return invalid("null argument");
    if (f->f.width() != 256 || f->f.height() != 240) return invalid("flash codes API requires 256x240");
    rn::FlashFrameInfo r = f->f.process(in, out, codes_in, codes_out);
    fillFlashInfo(r, info);
    if (codes_ok) *codes_ok = r.codesOk ? 1 : 0;
    return RN_OK;
  });
}

}  // extern "C"
