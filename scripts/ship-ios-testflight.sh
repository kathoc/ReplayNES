#!/bin/sh
# Sends BOTH iPhone / iPad apps to internal TestFlight testing: ReplayNES (apps/ios/scripts/build-device.sh
# --testflight) and ReplayArcade (products/ReplayArcade/scripts/build-ios.sh testflight).
#
# Why one script (2026-12-20): apps/ios and apps/macos/Sources are shared, so an iOS change is in both apps, but
# only ReplayArcade was sent and the author tested ReplayNES without the fix. Both are sent, one after the other;
# the script fails (exit 1) unless both uploaded, and names the one that did not. The author's rule: iPhone / iPad
# builds go through TestFlight, not devicectl.
#
#   scripts/ship-ios-testflight.sh            both
#   scripts/ship-ios-testflight.sh --check    only says what would be sent (versions, build number, tree state)
# Logs: $TMPDIR/ship-ios-testflight-<build>-{nes,arcade}.log
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
BUILD="$(git -C "$ROOT" rev-list --count HEAD)"
NES_VERSION="$(sed -n 's/^project(ReplayNES VERSION \([0-9.]*\).*/\1/p' "$ROOT/CMakeLists.txt")"
ARC_VERSION="$(sed -n 's/^set(RN_PRODUCT_VERSION "\(.*\)")/\1/p' "$ROOT/products/ReplayArcade/cmake/product.cmake")"
echo "==> ReplayNES $NES_VERSION ($BUILD), ReplayArcade $ARC_VERSION ($BUILD)"
# The build number is the commit count: uncommitted changes go up under the last commit's number, which
# App Store Connect takes only once per app.
if [ -n "$(git -C "$ROOT" status --porcelain --untracked-files=no --ignore-submodules=dirty)" ]; then
  echo "note: uncommitted changes are in this build; build $BUILD can be uploaded once per app"
fi
[ "${1:-}" = "--check" ] && exit 0

LOGDIR="${TMPDIR:-/tmp}"
failed=""
run() {  # name, log, command...
  name="$1"; log="$2"; shift 2
  echo "==> $name: uploading (log $log)"
  if "$@" >"$log" 2>&1 && grep -q "==> uploaded" "$log"; then
    grep "==> uploaded" "$log"
  else
    echo "error: $name was not uploaded; from its log:"
    grep -E "error:|ERROR|FAILED" "$log" | tail -8 || tail -5 "$log"
    failed="$failed $name"
  fi
}
run ReplayNES "$LOGDIR/ship-ios-testflight-$BUILD-nes.log" "$ROOT/apps/ios/scripts/build-device.sh" --testflight
run ReplayArcade "$LOGDIR/ship-ios-testflight-$BUILD-arcade.log" "$ROOT/products/ReplayArcade/scripts/build-ios.sh" testflight
if [ -n "$failed" ]; then
  echo "FAILED:$failed (the other one is uploaded: the two apps differ until this is fixed)"
  exit 1
fi
echo "==> both uploaded ($BUILD)"
