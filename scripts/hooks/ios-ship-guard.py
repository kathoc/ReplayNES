#!/usr/bin/env python3
"""PreToolUse hook (Bash): iPhone / iPad builds reach the author only through TestFlight, both apps at once.

The author's rules (2026-12-20):
- iPhone / iPad builds go through TestFlight, not a direct install (devicectl): a direct install replaced the
  TestFlight app of the same bundle id and the author tested a different build than the one reported.
- apps/ios and apps/macos/Sources are shared by ReplayNES and ReplayArcade, so both go up together:
  scripts/ship-ios-testflight.sh. Only ReplayArcade had been sent and ReplayNES was tested without the fix.

Blocks (exit 2, the reason on stderr for the agent):
- a single app's TestFlight upload (build-ios.sh testflight / build-device.sh --testflight) outside the script;
- a direct install to a device: devicectl ... install, build-ios.sh device --install, build-device.sh --install.
Simulators (simctl, build-ios.sh sim) are not affected.
"""
import json
import re
import sys


def main() -> int:
    try:
        data = json.load(sys.stdin)
    except Exception:
        return 0
    if data.get("tool_name") != "Bash":
        return 0
    cmd = (data.get("tool_input") or {}).get("command") or ""
    if "ship-ios-testflight.sh" in cmd:
        return 0
    single = re.search(r"build-ios\.sh\s+testflight\b", cmd) or re.search(r"build-device\.sh\b[^\n;&|]*--testflight", cmd)
    if single:
        print("ios-ship-guard: a single app's TestFlight upload. ReplayNES and ReplayArcade share the iOS code: "
              "send both with scripts/ship-ios-testflight.sh (it fails unless both uploaded).", file=sys.stderr)
        return 2
    direct = (re.search(r"devicectl\s+device\s+install\b", cmd)
              or re.search(r"build-ios\.sh\s+device\b[^\n;&|]*--install", cmd)
              or re.search(r"build-device\.sh\b[^\n;&|]*--install", cmd))
    if direct:
        print("ios-ship-guard: a direct install to an iPhone / iPad. The author's rule (2026-12-20): iPhone / iPad "
              "builds go through TestFlight - scripts/ship-ios-testflight.sh (both apps). A direct install replaces "
              "the TestFlight app of the same bundle id.", file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
