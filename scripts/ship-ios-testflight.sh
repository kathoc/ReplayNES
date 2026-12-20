#!/bin/sh
# Sends BOTH iPhone / iPad apps to internal TestFlight testing: ReplayNES (apps/ios/scripts/build-device.sh
# --testflight) and ReplayArcade (products/ReplayArcade/scripts/build-ios.sh testflight).
#
# Why one script (2026-12-20): apps/ios and apps/macos/Sources are shared, so an iOS change is in both apps, but
# only ReplayArcade was sent and the author tested ReplayNES without the fix. Both are sent, one after the other;
# the script fails (exit 1) unless both uploaded, and names the one that did not. The author's rule: iPhone / iPad
# builds go through TestFlight, not devicectl.
#
# Before any upload the simulator checks run (scripts/ios-gate-tests.txt, on an iPad and an iPhone simulator; the
# author's rule, 2026-12-20: a D-pad fix went up unconfirmed and did not work). One failure: nothing is sent.
#
#   scripts/ship-ios-testflight.sh            the checks, then both
#   scripts/ship-ios-testflight.sh --check    only says what would be sent (versions, build number, tree state)
#   scripts/ship-ios-testflight.sh --gate     only the simulator checks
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

# The simulator checks (ReplayNES's project: the iOS code both apps share; its UI tests target).
gate() {
  ids=""
  while IFS= read -r line; do
    case "$line" in ''|'#'*) continue ;; esac
    ids="$ids -only-testing:$line"
  done < "$ROOT/scripts/ios-gate-tests.txt"
  [ -n "$ids" ] || { echo "error: no checks in scripts/ios-gate-tests.txt"; return 1; }
  XG="$(command -v xcodegen || echo "$HOME/.local/bin/xcodegen")"
  (cd "$ROOT/apps/ios" && "$XG" generate --quiet) || return 1
  for sim in "${SHIP_IOS_IPAD:-iPad Pro 13-inch (M5)}" "${SHIP_IOS_IPHONE:-iPhone 18 Pro}"; do
    log="${TMPDIR:-/tmp}/ship-ios-gate-$BUILD-$(echo "$sim" | tr -c 'A-Za-z0-9' '-').log"
    echo "==> simulator checks on $sim (log $log)"
    # shellcheck disable=SC2086
    xcodebuild -project "$ROOT/apps/ios/ReplayNES.xcodeproj" -scheme ReplayNESTouchUI \
      -destination "platform=iOS Simulator,name=$sim" -derivedDataPath "$ROOT/build/ios-gate" $ids test >"$log" 2>&1
    rc=$?
    grep -E "Test Case .*(passed|failed)|error: .*XCT" "$log" | sed 's/^/    /'
    # "TEST SUCCEEDED" with no test run is no check (a renamed class): at least one passed, none failed.
    if [ $rc -ne 0 ] || ! grep -q "TEST SUCCEEDED" "$log" || ! grep -qE "Test Case .*passed" "$log"; then
      echo "error: the simulator checks failed on $sim: nothing is uploaded"; return 1
    fi
  done
}
gate || exit 1
[ "${1:-}" = "--gate" ] && exit 0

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
# The numbers each upload printed: its own script counts the commits when it starts (a commit made meanwhile moves
# it on; 2026-12-20 this line said 533 for two builds 534).
echo "==> both uploaded: $(grep -h "==> uploaded" "$LOGDIR/ship-ios-testflight-$BUILD-nes.log" "$LOGDIR/ship-ios-testflight-$BUILD-arcade.log" | sed 's/==> uploaded //; s/ for internal TestFlight testing//' | tr '\n' ';')"
