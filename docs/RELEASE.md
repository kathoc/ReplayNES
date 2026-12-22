# Release procedure (macOS; Linux / Steam Deck in step 7; Windows in step 8; Android in step 9)

Pushing trunk to the two GitHub pages (the monorepo, 2026-11-19): kathoc/ReplayNES's main is trunk
(`git push gh-nes trunk:main`, fast-forward only); kathoc/ReplayArcade's main is trunk plus
`.github/README.md` (ReplayArcade's README, which GitHub shows there instead of the top README.md),
pushed with `scripts/push-arcade-page.sh` (`--dry-run` shows the commit first). The script makes that
commit from trunk without touching the working tree, moves the page forward only, and stops when the
page has anything else. trunk itself never has `.github/README.md`.

1. Bump the version by hand: `MARKETING_VERSION` / `CURRENT_PROJECT_VERSION` (must increase every
   release; Sparkle compares it as `sparkle:version`) in `apps/macos/project.yml`, and
   `project(ReplayNES VERSION ...)` in `CMakeLists.txt`.
2. Run engine tests: `cmake -G Ninja -S . -B build -DCMAKE_BUILD_TYPE=Release && ninja -C build && ctest --test-dir build`
3. Run app tests: `scripts/test-macos.sh`
4. Build and prepare the update feed: `scripts/release.sh <version>`
   - runs `scripts/build-macos.sh` → `build/ReplayNES.app`, `dist/ReplayNES-<version>-macOS-arm64.zip`
     (ad-hoc signed; zip contains the app, README, LICENSE, THIRD_PARTY_NOTICES)
   - signs the zip with Sparkle's `sign_update` (EdDSA key: the key file, else the login keychain) and writes
     `dist/appcast.xml` (one item; enclosure = this release's zip asset URL; release notes link =
     the GitHub release page; minimum macOS = `LSMinimumSystemVersion`)
   - prints the commands below; it does not tag, push or upload anything.
5. Tag and publish (the release must be the **latest** release, and must carry `appcast.xml`):
   ```
   git tag v<version> && git push origin v<version>
   gh release create v<version> dist/ReplayNES-<version>-macOS-arm64.zip dist/appcast.xml \
     --repo kathoc/ReplayNES --title "ReplayNES <version>" --notes-file <notes>
   ```
6. Check: `curl -sL https://github.com/kathoc/ReplayNES/releases/latest/download/appcast.xml` shows the
   new version, and an installed previous version finds it via "Check for Updates…".
7. Linux / Steam Deck (same version; also bump `project(ReplayNESLinux VERSION ...)` in
   `apps/linux/CMakeLists.txt` and add a `<release>` to
   `apps/linux/flatpak/io.github.replaynes.ReplayNES.metainfo.xml`): `scripts/publish-flatpak-repo.sh`
   (see "Linux: Flatpak repository" below), then attach the bundle to the release:
   `gh release upload v<version> dist/io.github.replaynes.ReplayNES-<version>-{x86_64,aarch64}.flatpak --repo kathoc/ReplayNES`
   (one bundle per architecture: x86_64 for the Steam Deck and PCs, aarch64 for ARM Linux handhelds).
8. Windows (same version, `project(ReplayNES VERSION ...)` already bumped in step 1): run the tests
   in the VM (`scripts/build-windows.sh && scripts/windows-vm/run-tests.sh`; needs Parallels Desktop
   **Pro/Business** for `prlctl exec`, else it fails with "available only in Parallels Desktop for
   Mac Pro or Business Edition"), then sign exactly the tested zips with
   `SKIP_BUILD=1 scripts/release-windows.sh <version>` (without `SKIP_BUILD` it rebuilds them), or
   `scripts/release-windows.sh <version>` → `dist/ReplayNES-<version>-windows-{x64,arm64}.zip`
   (with `WinSparkle.dll`) and `dist/appcast-windows.xml`, signed with the same EdDSA key (see
   "Windows: WinSparkle feed" below). Upload all three to the release:
   `gh release upload v<version> dist/ReplayNES-<version>-windows-*.zip dist/appcast-windows.xml --repo kathoc/ReplayNES`.
   Check: `curl -sL https://github.com/kathoc/ReplayNES/releases/latest/download/appcast-windows.xml`.
9. Android (preview, arm64, sideload; same version): bump `versionName` and `versionCode` (must
   increase every release) in `apps/android/app/build.gradle.kts`, then
   `cd apps/android && JAVA_HOME=<JDK 21> ./gradlew assembleRelease` (NDK 26.1.10909125, SDK CMake
   3.22.1). Check the signer with `apksigner verify --print-certs app/build/outputs/apk/release/app-release.apk`
   (SHA-256 `fbcf00f11daab6095343fff420d0dcdb693f152ec6b30fc27fe7bef683f43264`), install it on an
   emulator or device, open the Test Cartridge and press a direction. Copy it to
   `dist/ReplayNES-<version>-android-arm64.apk` and upload it:
   `gh release upload v<version> dist/ReplayNES-<version>-android-arm64.apk --repo kathoc/ReplayNES`.
   There is no update feed: users install the newer APK over the old one.

## iPhone / iPad: TestFlight, both apps at once

The author's rule (2026-12-20): iPhone / iPad builds reach the author only through internal TestFlight testing,
and ReplayNES and ReplayArcade always go up together - apps/ios and apps/macos/Sources are shared, so an iOS
change is in both apps.

```sh
scripts/ship-ios-testflight.sh --check   # versions, the build number (the commit count), uncommitted changes
scripts/ship-ios-testflight.sh           # ReplayNES, then ReplayArcade; exit 1 unless both uploaded
```

- Commit, upload and push without waiting for the author's go-ahead (the author, 2026-12-20).
- A check counts only when it failed on the build before the fix (a check that passes there does not reach the bug). A device's controller goes to the simulator as a real controller attached to the Mac, not GCVirtualController. Read the device's controller log before writing a fix.
- After a fix, check it as the author uses that screen (the presses they go on to make, seen in screenshots), and adjust the gate each time: add the check that catches the new fault (failing before the fix), take out checks that catch nothing.
- The simulator checks come first (`scripts/ios-gate-tests.txt`, on an iPad and an iPhone simulator; `--gate` runs
  only them). One failure: nothing is sent. Every iOS fault fixed adds the UI test that reproduces it there - it must
  fail before the fix (check that) and pass after (the author, 2026-12-20: a D-pad fix went up unconfirmed). A
  simulator pass is not the author's device: say which path the test covers and what only the device can show.
- No direct install (devicectl, `build-ios.sh device --install`, `build-device.sh --install`): it replaces the
  TestFlight app of the same bundle id, and the author tested a different build than the one reported.
- A build number goes up once per app: commit first, or a second upload of the same commit is refused.
- Claude Code enforces both: `scripts/hooks/ios-ship-guard.py` (PreToolUse, registered in the local
  `.claude/settings.json`) blocks a single app's upload and a direct install.
- Tell the author the version and build number sent, and that Apple's processing takes 10-30 minutes; read the
  build on the device (`devicectl device info apps`) before reading its logs.

## Android release signing

- Dedicated key (created 2026-11-05 on macsrv; RSA 4096, PKCS12, alias `replaynes`), in
  `~/.config/replaynes/android-release.jks`; its password and the path are in
  `~/.config/replaynes/android-signing.properties` (directory 700, files 600). Gradle reads that
  file (`REPLAYNES_ANDROID_SIGNING=<file>` overrides the path); without it the release APK is
  unsigned. Never commit either file, never print the password (apps/android/README.md).
- **Back up both files offline** (encrypted USB / password manager). Android installs an update only
  when it is signed with the same key as the installed app: losing the key means every sideloaded
  install must be uninstalled, losing its app data, before a newer version can be installed.

## Automatic updates (Sparkle 2)

- Feed: `SUFeedURL` = `https://github.com/kathoc/ReplayNES/releases/latest/download/appcast.xml`
  (set in `apps/macos/project.yml`). Every release uploads its own `appcast.xml`, so "latest" always
  serves the newest item. Do not mark a release as pre-release/draft if it should be offered.
- **Release machine: macsrv** (since 2026-11-05; `~/Playground/ReplayNES`, user `fugudaro`). macOS,
  Windows (built with llvm-mingw 20260922 in `~/.local/opt/llvm-mingw`; the VM tests need
  `prlctl exec`, i.e. **Parallels Desktop Pro or Business**, which macsrv's Parallels is not yet, so
  0.6.5's Windows tests ran in the old MacBook's Parallels VM on macsrv's build outputs, the exes
  checked by SHA-256), Android and the Linux Flatpak (Lima VM, see
  "Linux: Flatpak repository") are all built, signed and published from it. Before that the release
  Mac was the old MacBook (user `sonohoka`), which still holds a copy of the Sparkle key file.
  On macsrv the Sparkle key exists **only as the key file** below (no keychain item was moved).
- Signing key: EdDSA (ed25519). The private key was created in the first release machine's login keychain
  (Keychain Access → item "https://sparkle-project.org", account `ReplayNES`); the public key is
  `SUPublicEDKey` in `project.yml`. `scripts/release.sh` aborts if the two do not match.
  Back it up (`.../Sparkle/bin/generate_keys --account ReplayNES -x <file>`, store offline, then delete
  the file); losing it means existing installs can never be updated automatically again. Restore on a
  new machine with `generate_keys --account ReplayNES -f <file>`.
  Sparkle tools live in `build/DerivedData-release/SourcePackages/artifacts/sparkle/Sparkle/bin/`
  after a build.
- **Signing key file** (2026-10-22, so the release can be signed over ssh: the login keychain is
  locked in an ssh session): the private key also lives in `~/.config/replaynes/sparkle-ed25519.key`
  on the release Mac only (directory 700, file 600; never in the repository, never copied to other
  machines except when the release machine moves: 2026-11-05 old MacBook → macsrv, checked by sha256). `scripts/release.sh` and `scripts/release-windows.sh` use it when it exists (or
  `ED_KEY_FILE=<file>`), else the keychain (`scripts/lib/sparkle-key.sh`). Either way the key's public
  half is derived (OpenSSL 3) and must equal `SUPublicEDKey`, or the script stops. Export it once on
  the Mac (asks for the login password):
  `security unlock-keychain ~/Library/Keychains/login.keychain-db && mkdir -p ~/.config/replaynes && chmod 700 ~/.config/replaynes && (umask 077; build/DerivedData-release/SourcePackages/artifacts/sparkle/Sparkle/bin/generate_keys --account ReplayNES -x ~/.config/replaynes/sparkle-ed25519.key)`.
  Trade-off: anyone who can read that file can sign updates for every installed copy; it is as
  sensitive as the keychain item (FileVault on, no backups of it outside the offline key backup).
  Delete the file to go back to keychain-only signing.
- Ad-hoc code signing: Sparkle accepts an update if its EdDSA signature verifies against the
  *installed* app's `SUPublicEDKey`; the Apple code signature only has to be valid (the ad-hoc,
  cdhash-based identity is allowed to change between versions). It refuses an update that is unsigned
  when the installed app is signed, so every release must stay (at least) ad-hoc signed.
  `scripts/build-macos.sh` signs inside-out per component (Sparkle's XPC services, `Autoupdate`,
  `Updater.app`, the framework, then the app) instead of `codesign --deep`.
  If a Developer ID becomes available, keep the same EdDSA key; switching the code-signing identity is
  then allowed by Sparkle.
- Never remove `SUPublicEDKey` or change it without a key-rotation release (Sparkle rejects updates
  that drop the key).
- Users are asked for permission before the first automatic check (Sparkle's standard prompt on the
  second launch). No system profile is sent.

### Local end-to-end update test (no GitHub)

```
# "new" build: e.g. bump to a test version, scripts/build-macos.sh, then
SKIP_BUILD=1 ZIP=<new zip> APP=<new app> DOWNLOAD_URL=http://127.0.0.1:8765/<zip name> \
  APPCAST=<dir>/appcast.xml scripts/release.sh <new version>
cp <new zip> <dir>/ && (cd <dir> && python3 -m http.server 8765 --bind 127.0.0.1) &
# run a copy of the *old* app (not /Applications) against the local feed and install immediately
<old>/ReplayNES.app/Contents/MacOS/ReplayNES -SUFeedURL http://127.0.0.1:8765/appcast.xml \
  -SUAutomaticallyUpdate YES -SUEnableAutomaticChecks YES --update-check-now
/usr/libexec/PlistBuddy -c 'Print :CFBundleShortVersionString' <old>/ReplayNES.app/Contents/Info.plist
```
The `-SU...` arguments live only in the argument domain (not persisted). Sparkle still writes
`SUHasLaunchedBefore` / `SULastCheckTime` to the `io.github.replaynes.ReplayNES` defaults and caches
to `~/Library/Caches/io.github.replaynes.ReplayNES`; remove them afterwards if needed.

## Windows: WinSparkle feed

- The Windows app (WinSparkle 0.9.4, `apps/windows/src/update_winsparkle.*`) reads
  `https://github.com/kathoc/ReplayNES/releases/latest/download/appcast-windows.xml`. **Every
  release that becomes "latest" must carry `appcast-windows.xml`** (also a macOS-only release: copy
  the previous Windows feed and assets, or Windows installs see no feed until the next one).
- Same format as `appcast.xml`; `sparkle:version` = the version string (`0.3.2`; WinSparkle compares
  it with the running `ReplayNES.exe`'s), one `<enclosure>` per architecture with
  `sparkle:os="windows-x64"` / `"windows-arm64"` and `sparkle:edSignature` = Sparkle's
  `sign_update` signature of the zip (the same EdDSA key as macOS; the Windows build embeds
  `SUPublicEDKey` from `apps/macos/project.yml`). WinSparkle refuses unsigned or wrongly signed
  updates ("The update is improperly signed").
- `scripts/release-windows.sh <version>` builds both zips (`scripts/build-windows.sh all`), checks
  that each contains `WinSparkle.dll`, signs them from the keychain (`SPARKLE_ACCOUNT`, checked
  against `SUPublicEDKey`) and writes the feed. The app installs a zip itself: WinSparkle verifies
  it, ReplayNES unpacks it and replaces its own folder after quitting (docs/WINDOWS.md).

### Local end-to-end update test (Windows VM, no GitHub)

```
# a throw-away key (never the release key) for both builds and the feed
python3 -c 'from cryptography.hazmat.primitives.asymmetric.ed25519 import Ed25519PrivateKey as K; from cryptography.hazmat.primitives import serialization as s; import base64; k=K.generate(); open("build/update-test/seed.txt","w").write(base64.b64encode(k.private_bytes(s.Encoding.Raw,s.PrivateFormat.Raw,s.NoEncryption())).decode()); print(base64.b64encode(k.public_key().public_bytes(s.Encoding.Raw,s.PublicFormat.Raw)).decode())'
PUB=<printed public key>
# old version, then the new one + its feed served from the Mac (Parallels host address 10.211.55.2)
BUILD_BASE=$PWD/build/update-test/old DIST=$PWD/build/update-test/old-dist VERSION_OVERRIDE=0.4.0-test \
  EXTRA_CMAKE_ARGS="-DRNW_UPDATE_PUBLIC_KEY=$PUB -DREPLAYNES_BUILD_TESTS=OFF" scripts/build-windows.sh aarch64
VERSION_OVERRIDE=1 BUILD_BASE=$PWD/build/update-test/new DIST=$PWD/build/update-test/feed \
  ED_KEY_FILE=$PWD/build/update-test/seed.txt DOWNLOAD_BASE=http://10.211.55.2:8765 \
  EXTRA_CMAKE_ARGS="-DRNW_UPDATE_PUBLIC_KEY=$PUB -DREPLAYNES_BUILD_TESTS=OFF" scripts/release-windows.sh 0.3.2-test
(cd build/update-test/feed && python3 -m http.server 8765 --bind 10.211.55.2) &
# in the VM: unzip the old zip anywhere, then (PowerShell)
#   $env:REPLAYNES_APPCAST_URL='http://10.211.55.2:8765/appcast-windows.xml'
#   .\ReplayNES.exe --library-root <test library> --script "wait 5; update apply"
# ("update apply" = check and install without asking; "Check for Updates…" asks first)
```
Result: the old app quits, the folder holds 0.3.2-test (`ReplayNES.exe --version`), the new version
runs with the same arguments, `%LOCALAPPDATA%\ReplayNES\Update\update.log` lists the install. A
feed with a corrupted signature must end in WinSparkle's "The update is improperly signed" with
nothing installed. WinSparkle keeps its state in `HKCU\Software\ReplayNES\WinSparkle`.

## Linux: Flatpak repository (GitHub Pages)

Installs of the Linux Flatpak update from a signed OSTree repository served by GitHub Pages:
`https://kathoc.github.io/ReplayNES/flatpak/` (branch `gh-pages`, folder `flatpak/`; Pages source
`gh-pages` `/`). Users install with
`flatpak install --user https://kathoc.github.io/ReplayNES/flatpak/io.github.replaynes.ReplayNES.flatpakref`
or with the release bundle, which is built with `--repo-url` and the key, so it registers the same
remote. The app's update notice (Flatpak portal) and `flatpak update` both use it.

**Release host since 2026-11-05: macsrv's Lima VM `flatpak`** (`HOST=lima-flatpak`; rtxsrv and the
Deck are no longer needed). The VM is Ubuntu 24.04 aarch64 (`vmType: vz`) with Rosetta binfmt, so the
VM builds both architectures: aarch64 natively, x86_64 with the x86_64 `org.freedesktop.Sdk//25.08`
and `org.flatpak.Builder` through Rosetta. The scripts pass `--arch=<arch>` to every flatpak command
(`ARCH` for `scripts/build-linux-flatpak.sh`, default x86_64; `ARCHES` for
`scripts/publish-flatpak-repo.sh`, default `"x86_64 aarch64"`). One signed repository holds both refs
(`app/io.github.replaynes.ReplayNES/<arch>/master`) and flatpak installs the device's own, so the
`.flatpakrepo` / `.flatpakref` are the same for every device. The Deck and rtxsrv build x86_64 only:
there, `ARCHES=x86_64` (an architecture left out keeps its last published commit). The aarch64 build
was added on 2026-11-06 (first built and started in the VM; not yet checked on an ARM handheld's
GPU and controls). Set up once:

```
limactl start --name=flatpak --tty=false scripts/lima/flatpak.yaml   # flatpak, ostree, gpg, rsync
# ~/.ssh/config, first line: Include ~/.lima/flatpak/ssh.config      (ssh lima-flatpak)
ssh lima-flatpak 'flatpak remote-add --user --if-not-exists flathub https://dl.flathub.org/repo/flathub.flatpakrepo'
# signing key into the VM (a pipe, never a file), from the Deck or rtxsrv; run it yourself in a terminal:
limactl shell flatpak -- sh -c 'mkdir -p ~/.local/share/replaynes-signing/gnupg && chmod 700 ~/.local/share/replaynes-signing ~/.local/share/replaynes-signing/gnupg' && ssh deck@steamdeck.local 'GNUPGHOME=~/.local/share/replaynes-signing/gnupg gpg --batch --export-secret-keys 5267770BF84CC0DA2FB9B8D093BCD9083B5DF142' | limactl shell flatpak -- sh -c 'GNUPGHOME=~/.local/share/replaynes-signing/gnupg gpg --batch --import'
```
Then a release is `HOST=lima-flatpak NO_PUSH=1 scripts/publish-flatpak-repo.sh && scripts/push-gh-pages.sh`
from macsrv. 0.6.5 was the first release built this way (bundle checked in the VM: x86_64 ELF,
`--version` 0.6.5; the signed repo read by a remote that has only `replaynes-repo.gpg`).

```
HOST=lima-flatpak scripts/publish-flatpak-repo.sh # on macsrv (current): build x86_64 + aarch64 in the VM, sign, update the repo, bundles, push gh-pages
ARCH=aarch64 HOST=lima-flatpak scripts/build-linux-flatpak.sh   # one test build + bundle (no repository, no signing)
ARCHES=x86_64 HOST=local scripts/publish-flatpak-repo.sh # on rtxsrv (2026-10-23 .. 0.6.4): build, sign, update the repo, bundle, push gh-pages (no Deck needed)
ARCHES=x86_64 scripts/publish-flatpak-repo.sh   # the same on the Deck (deck@steamdeck.local)
NO_PUSH=1 scripts/publish-flatpak-repo.sh  # stop before the push (inspect build/gh-pages first)
scripts/push-gh-pages.sh                   # then publish that prepared commit (the forced push, checked)
SKIP_BUILD=1 ...                           # reuse the Deck's last build (~/ReplayNES-dev/repo)
TARGET=test scripts/publish-flatpak-repo.sh   # local test repo on the Deck (~/ReplayNES-dev/test-repo, file://)
```

**Updates on the Deck come from where the app was installed.** `scripts/build-linux-flatpak.sh` without
`NO_INSTALL=1` installs the Deck's own build from its local repo (origin `replaynes1-origin`,
`file:///home/deck/ReplayNES-dev/repo`); that install then only "updates" from the Deck's builds and
never sees the published repository (2026-10-23: the Deck stayed on 0.6.3 while 0.6.4 was published
from rtxsrv). For a device that should follow releases, install from the published repo:
`flatpak install --user --reinstall -y replaynes io.github.replaynes.ReplayNES` (after
`flatpak install --user …/io.github.replaynes.ReplayNES.flatpakref` has added the `replaynes` remote;
app data in `~/.var/app/` is kept). `flatpak list --user --app --columns=application,version,origin`
shows the origin.

What it does: builds with `scripts/build-linux-flatpak.sh` (no install, no bundle) on the Deck;
copies the published repository (gh-pages `flatpak/`, worktree `build/gh-pages`) to the Deck; adds
the build as a new commit with `flatpak build-commit-from --gpg-sign` (subject "ReplayNES
<version>"); `flatpak build-update-repo --gpg-sign --generate-static-deltas --prune
--prune-depth=KEEP-1` (signed summary, deltas, only the last `KEEP`=3 commits kept, the `.Debug`
extension is never published); writes `ReplayNES.flatpakrepo` and
`io.github.replaynes.ReplayNES.flatpakref` (base64 public key embedded, `RuntimeRepo` = Flathub);
builds `dist/io.github.replaynes.ReplayNES-<version>-<arch>.flatpak` (one per architecture) from the signed commit with
`--repo-url` + `--gpg-keys`; copies the repository back and commits gh-pages as **one orphan commit,
force-pushed** by `scripts/push-gh-pages.sh` (checks: one orphan commit titled "Flatpak repository: ...", with `flatpak/summary` and `ReplayNES.flatpakrepo`; https with gh's login, since rtxsrv's ssh key is a read-only deploy key; allowed in Claude Code's settings as a fixed step, 2026-10-23) (old repository objects never pile up in git history; the repo is ~10 MB). It enables
Pages on the first push (`gh api -X POST repos/kathoc/ReplayNES/pages`). Pages takes a minute or two
to deploy and its CDN caches files ~10 minutes, so clients can see the new summary a little later.

Check from a Linux machine / the Deck:
`flatpak remote-ls --user replaynes` (or the bundle's `replaynes-origin`), `flatpak update --user`.

Self-updates must not need new sandbox permissions: the portal refuses an update whose
`finish-args` add permissions ("requires new permissions"); such a release reaches users only through
`flatpak update` / Discover. Keep `finish-args` stable, or announce it. `scripts/publish-flatpak-repo.sh`
checks it: a permission added since the last `v*` release stops it until the release notes say so and it is
rerun with `NEW_PERMISSIONS=1` (0.6.6 added two unannounced; a Steam Deck's in-app update failed, 2026-11-17).

### Signing key (GPG)

- Dedicated key "ReplayNES Flatpak Repo", RSA 4096, no expiry, fingerprint
  `5267770BF84CC0DA2FB9B8D093BCD9083B5DF142`. Public key: `apps/linux/flatpak/replaynes-repo.gpg`
  (also embedded in the `.flatpakrepo` / `.flatpakref` and in every bundle).
- Private key: in macsrv's Lima VM `flatpak` (since 2026-11-05, the release host), and also on **rtxsrv** (2026-10-23 .. 0.6.4, then the release host: `HOST=local`, so a release no longer
  needs the Deck awake) and on the **Steam Deck**, GnuPG home `~/.local/share/replaynes-signing/gnupg`
  (mode 700 on both), **without a passphrase** so that the publish script can sign unattended. Moved
  over ssh by a pipe (`gpg --export-secret-keys | gpg --import`, never written to a file). Risk: anyone
  with access to either account (or a copy of the folder) can sign repository updates that every
  installed ReplayNES accepts. Keep both accounts protected, never copy the folder into a repo,
  backup or sync folder unencrypted, and **never commit the private key**.
- rtxsrv build host: flatpak (1.18) from the system, Flathub remote, `org.freedesktop.Sdk//25.08`,
  `org.freedesktop.Platform//25.08` and `org.flatpak.Builder` installed `--user`; the build tree is
  `~/ReplayNES-dev` like on the Deck. Verified 2026-10-23: `HOST=local TARGET=test` built, signed (the key's
  signature checked by a remote with only `replaynes-repo.gpg`) and bundled 0.6.3 without the Deck.
  The very first run on a fresh `~/ReplayNES-dev` failed while mirroring Nestopia ("Failed to
  download sources: module replaynes: Directory not empty", right after `git lfs fetch`); the second
  run, with the mirror in place, passed. Cause not determined (flatpak-builder 1.4.9); if it recurs on
  a fresh tree, run again.
- Backup (store it offline / in a password manager, then delete the file):
  ```
  ssh deck@steamdeck.local 'GNUPGHOME=~/.local/share/replaynes-signing/gnupg gpg --export-secret-keys --armor 5267770BF84CC0DA2FB9B8D093BCD9083B5DF142' > replaynes-repo-secret.asc
  ```
  The revocation certificate is in `~/.local/share/replaynes-signing/gnupg/openpgp-revocs.d/`; back it
  up the same way.
- Restore (new Deck / build host):
  ```
  mkdir -p ~/.local/share/replaynes-signing/gnupg && chmod 700 ~/.local/share/replaynes-signing ~/.local/share/replaynes-signing/gnupg
  GNUPGHOME=~/.local/share/replaynes-signing/gnupg gpg --batch --import replaynes-repo-secret.asc
  ```
  (`SIGN_HOME` / `GPG_KEY` override the location / key for `scripts/publish-flatpak-repo.sh`.)
- Losing the key: existing installs reject a repository signed by another key. Recovery = a new key,
  new `.flatpakrepo` / `.flatpakref`, and users re-add the remote
  (`flatpak remote-modify --user --gpg-import=<new key> replaynes`) or reinstall.

### Local end-to-end update test (Flatpak, on the Deck)

```
TARGET=test scripts/publish-flatpak-repo.sh            # version N into ~/ReplayNES-dev/test-repo (file://)
# on the Deck: install the test bundle (it points to the test repo)
flatpak install --user -y --bundle ~/ReplayNES-dev/test-io.github.replaynes.ReplayNES-<N>-x86_64.flatpak
# bump to N+1 locally (CMakeLists.txt, apps/linux/CMakeLists.txt, metainfo; do not commit), then
TARGET=test scripts/publish-flatpak-repo.sh
# portal check interval is 30 min: for the test run flatpak-portal with a short one (same ssh session)
systemctl --user stop flatpak-portal; /usr/lib/flatpak-portal --replace --poll-timeout=15 &
flatpak run io.github.replaynes.ReplayNES --script "updatewait available 120; update apply; updatewait installed 240; update restart"
flatpak ps --columns=pid,application,commit   # the restarted instance runs the new commit
```
Afterwards reinstall from the real repository (`.flatpakref` or the published bundle) and
`pkill -x flatpak-portal` (it is started again on demand).

## Developer ID signing + notarization (when a Developer ID is available)

```
SIGN_IDENTITY="Developer ID Application: <NAME> (<TEAMID>)" scripts/build-macos.sh
# SIGN_IDENTITY is used for every component (Sparkle helpers/framework get hardened runtime).
# Not automated yet for notarization: the app itself also needs --options runtime and a secure
# --timestamp (build-macos.sh currently passes --timestamp=none).
ditto -c -k --keepParent build/ReplayNES.app ReplayNES.zip
xcrun notarytool submit ReplayNES.zip --keychain-profile <profile> --wait
xcrun stapler staple build/ReplayNES.app
spctl --assess --type execute -vv build/ReplayNES.app
```
Re-zip the stapled app for distribution. The app needs no special entitlements (it is not sandboxed; network access is only used by Sparkle).
After re-zipping, re-run `sign_update` / `scripts/release.sh` steps so the appcast signature matches the final zip.

## License compliance checklist

- Release zips include `LICENSE` (GPL-2.0) and `THIRD_PARTY_NOTICES.md` (the Windows zips also
  WinSparkle's notices there, as it ships `WinSparkle.dll`).
- The tag must contain the submodule commit used for the build (corresponding source).
- Never attach ROMs or projects containing copyrighted material to a release.
