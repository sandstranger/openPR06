# openPR06 Release Completion List

Use this file as the source list for release changelog entries.

**Release, 15 December 2026:** **0.16.0, the Talon Edition**, follows
0.15.0, the First Contact Edition (22 November 2026). Its player-facing notes
are [releases/v0.16.0.md](releases/v0.16.0.md), curated from the 0.16.0
section of [releases/unreleased.md](releases/unreleased.md); 0.15.0's are
[releases/v0.15.0.md](releases/v0.15.0.md). The release tooling uses
`docs/dev/releases/v<version>.md` as the GitHub release body when the file is
on the released commit. To cut a release:

- `.github/workflows/manual-release.yml`, adapted from openQ4's on 22 November
  2026, builds and publishes openQ4's desktop platform set: Windows x64 and
  ARM64, Linux x64 and ARM64 (preview) with AppImages, and macOS ARM64 OpenGL
  and Metal-bridge variants (unsigned preview). Run the workflow from `main`
  with `version_override=<version>` and `draft=true`, check the draft's assets,
  then publish it.
- Android is not part of 0.15.0 or 0.16.0. Since 22 November 2026 the build works: the
  GLES module has its own ARB-program hooks, the host is openPR06's
  (`libopenpr06.so`, the unified `libgame_arm64.so`, `basepr/`, application
  ID `com.darkmatter.openpr06`, setup that checks a PREY `base/` in either
  retail layout), and a push-triggered CI probe ran the native build, Gradle
  `assembleRelease` and `verify_android_apk.py` on a CI-signed APK. What is
  left before `manual-release.yml` gets openQ4's "Android APK" lane
  (`uses: ./.github/workflows/android-build.yml`, `signing: release`):
  - **Signing (maintainer):** create an Android release key, keep an
    independent secure backup (every later update must use the same key), add
    the repository secrets `ANDROID_RELEASE_KEYSTORE_BASE64` (the PKCS#12
    keystore, base64), `ANDROID_RELEASE_STORE_PASSWORD`,
    `ANDROID_RELEASE_KEY_PASSWORD` and `ANDROID_RELEASE_KEY_ALIAS`, and commit
    its public certificate as `mobile/android/release-signing-cert.pem`
    (`keytool -exportcert -rfc`). The lane then passes the secrets with
    `secrets: inherit` and needs the release's content-pack artifact, as
    openQ4's does.
  - **Device testing:** no openPR06 APK has run on a device. Install, setup
    with a real PREY `base/` folder (CD and digital layouts), a single-player
    map, multiplayer, touch controls, suspend/resume and the GLES renderer's
    output on PREY maps all remain untested; the GLES module draws no retail
    ARB-program interaction stages yet.
  See [android-build.md](android-build.md#openpr06-status).
- Pass the version explicitly (`version_override=0.16.0`). The automatic bump
  gave `0.15.000` for 0.15.0.
- A local clone that fetched the `openq4-upstream` remote carries openQ4's
  release tags (`v0.13.0` to `v0.14.1`), and the release tooling then takes
  `v0.14.1` as the previous openPR06 release. `origin` has no such tags, so a
  CI checkout is unaffected; check before running the tooling locally.
- [LICENSING.md](../../LICENSING.md) leaves the distribution of the linked
  GPL engine and SDK-EULA game module as an open question, and asserts no
  answer to it. The maintainer accepted publishing the binaries on that basis
  on 22 November 2026, as openQ4 does with its SDK-derived game code.
- The release is not announced on Discord: `discord-release.yml` stays off
  until the repository opts in.

Process:
1. Add completed work under "Ready For Changelog".
2. When cutting a release, move shipped items into release notes.
3. Keep remaining work in "Carry Forward".

## Ready For Changelog

- [x] Repository rebranded from OpenQ4 to openPR06 at Meson/project tooling level.
- [x] Canonical companion game sources now stage directly from `OpenPrey-game`; companion copies of engine/SDK headers are excluded.
- [x] Legacy external companion-repo build references removed from active build/docs/tooling paths.
- [x] VS Code tasks/launch settings refreshed for openPR06 naming.
- [x] Documentation set refreshed for openPR06 migration scope.
- [x] `fs_basepath` auto-discovery switched from Quake 4 Steam/GOG assumptions to Prey CD-era registry + legacy-path discovery.
- [x] Game-module loader/build updated to use a unified Prey module (`game_<arch>`) for both SP and MP paths.
- [x] Root Meson builds and stages one unified `game_<arch>` module from `src/game`, `src/Prey`, and `src/preyengine` in the companion repository.
- [x] Engine Session/Async `idGame` call sites aligned to current Prey game API signatures to unblock engine target compilation.
- [x] Meson build graph updated so `-Dbuild_games=false` no longer compiles game-idlib targets, allowing clean engine-only validation builds.
- [x] Runtime packaging keeps `basepr/game_<arch>` loose and assembles openPR06-owned content as `basepr/pak0.pk4` and `basepr/pak1.pk4`.
- [x] Archive/AppImage tooling is rebranded for openPR06 and retains explicit Wayland/X11 runtime boundaries.
- [x] Active validation builds the unified game-module layout on Windows x64 and Linux x64; inherited split-module workflow fixtures are manual-only and unconditionally disabled pending a clean openPR06 redesign.
- [x] Prey game library imported in-tree under `src/game`, `src/Prey`, and `src/preyengine` with its history, under the Prey SDK EULA (`LICENSES/PREY-SDK-EULA.rtf`); configure-time companion staging and its helper scripts removed.
- [x] Engine merged forward to current upstream OpenQ4 `main`.
- [x] openQ4 sync through `5b05dd747` (6 December 2026) takes three default changes from openQ4's FPS-08 round. `r_heatHazeDepthReject` defaults to `-1`, automatic: heat haze keeps refracting nothing in front of it from the Performance preset up, and on Minimum, Low Power and Low only in a view that already copied the scene depth, which saves those presets a depth copy a frame (`1` restores the fix everywhere). Vulkan's `r_vkPortalSkyMask` defaults to `-1`: the sky-masking pass runs only with ambient occlusion on, where it saves time (`1` always, `0` never; the picture is the same). Vulkan's `r_vkSSAODeferredNormal` defaults to `1`: ambient occlusion reconstructs its normals from depth in the resolve, which openQ4 measured as bit-identical and cheaper (`0` for comparison). Evidence: openQ4's performance-report sections 38 and 39.
- [x] The same sync retunes volumetric lighting, which stays off by default (openQ4 `56bcdda06`): each light's haze levels off and a total limit keeps a room from turning milky, with the phase function normalised, so the defaults move to `r_volumetricIntensity 24.0` (was `12.0`), `r_volumetricSunIntensity 0.24` (was `0.08`), `r_volumetricAnisotropy 0.52` (was `0.35`), `r_volumetricLightLimit 0.25` (was `0.35`), `r_volumetricFillLimit 0.02` (was `0.08`) and `r_froxelVolumetricDensity 0.00006` (was `0.00012`). With volumetric lighting off the picture and cost are unchanged; with it on, rooms are less washed out at about the same brightness of beams and shafts.
- [x] openQ4 sync through `7001a61a5` (14 December 2026) takes five default changes. `r_screenshotFormat` defaults to `1`: automatically named screenshots are PNG instead of TGA (`0` restores TGA). The level-load cache no longer flushes each cache file to disk before promoting it (`com_levelLoadCacheSync 0`; the promotion stays atomic, and a torn file fails its integrity check and is rebuilt), and admits up to 512 learned sources per map instead of 64 (`com_levelLoadPreloadMaxEntries`; a saved 64 is migrated to 512 once). `r_rendererModernClassicShapes` defaults to `127`, adding bit 64, so the guarded modern GL path can keep frames with shadow-mapped lights; that path stays opt-in, and ARB2 remains the default. `r_renderApi` gains a `vulkan` default only for the static renderer build used by openQ4's Apple mobile lane; desktop keeps `best` and Android `gles`.

## Carry Forward

- [ ] Validate default launch/map flow for Prey SP and MP in staged `.install/` runs.
- [ ] Finalize classic `pak000..pak004` checksum baseline (consolidated `pak_data/pak_sound/pak_en_*` baseline is now published).
- [ ] Continue reducing inherited Quake 4-specific assumptions in runtime/gameplay paths.
- [ ] Complete gameplay/runtime verification of the in-tree `src/Prey` and `src/preyengine` trees.
- [ ] Complete retail parity checks for the restored Doom 3/Prey particle, FX, and beam paths.
- [ ] Extend CI/runtime checks for openPR06-specific smoke tests.
- [ ] Rebuild the nightly publication lane (the manual release lane, AppImages included, was rebuilt for 0.15.0 on openQ4's desktop platform set). The AppImage still has no Wayland/X11 runtime smoke: it needs an assetless startup PREY's game module does not offer.
- [ ] Before any macOS package ships: macOS floor-version evidence is recorded for the documented `macOS 11` floor under the inherited `docs/dev/macos-support-matrix-policy.md`, and its notes do not imply native Metal or native Cocoa/OpenGL backend support (`docs/dev/macos-renderer-backend-policy.md`).
