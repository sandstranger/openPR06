# openPR06 in the com.mobilerpgpack.phone app

This branch (`android`) builds openPR06 inside the com.mobilerpgpack.phone Android launcher, which builds every
engine it carries with CMake: the top-level `CMakeLists.txt` includes `android/Android.cmake` and is used by the
app only. openPR06's own build stays Meson.

What differs from upstream's Android build:

- **Renderer**: PREY's own OpenGL ES 3.2 tile renderer (`librenderer-gles_<arch>.so`, `src/renderer/GLES3`,
  `android/GLES3_RENDERER.md`) in place of upstream's GLES module and of the OpenGL module: the GL module's front
  end and images with a backend of its own, GLSL ES 3.20 only, PREY's ARB programs rewritten by hand, glad for
  OpenGL ES 3.2 (`android/glad_gles3`, an ES 3.2 context required) on the driver's EGL or ANGLE's, ANGLE's program cache and Swappy frame
  pacing from the app's AndroidGraphicsLayer (`src/renderer/OpenGL/gl_ContextSDL3.cpp`). No gl4es.
- **Tile GPUs** (Mali, Adreno, PowerVR):
  - the frame draws into a target of its own (MSAA on the tile with `EXT_multisampled_render_to_texture`), starts
    with the pass' clear and ends with depth and stencil invalidated and one draw into the invalidated window,
    r_brightness / r_gamma with it; captures blit out of a single-sampled read of it;
  - shadow maps, all of a view's before the view, in two atlases (`r_useShadowMap` 1); lights without stencil
    batched four light stages a draw; the depth pre-pass and the shadow casters instanced and the world merged;
  - render targets from a pool, made on first use, freed when unused; no `glFinish` / `glFlush`; no write into a
    buffer the GPU may be reading (the Doom 3 BFG port's Mali rules).
- **Textures** (`android/gpu`): ASTC LDR (core in OpenGL ES 3.2), encoded by the app's astc-encoder (`AstcTextures`,
  `app/src/main/jni/astcencsources`), for every texture - DXT in hardware or not: the context reports no DXT and no
  BPTC, so the engine decodes the DDS files as it does the TGA and the like (the old upload-time DXT to ETC2
  transcoder of the gl4es days is gone, its `openpr06_etc2` cache folder deleted at the context's creation). The
  decoded textures go through `R_ASTCFormatForUsage` (`image_useASTC` 2 by default): specular and diffuse as
  `FMT_ASTC`, the launcher's footprint (`MOBILERPGPACK_ASTC_BLOCK`); the 2D/HUD/menu images, nopicmip materials, fonts,
  runtime atlases and cube maps as `FMT_ASTC_4x4`; bump maps as `FMT_ASTC_NORMAL` (X + Y at 4x4, Z rebuilt by the
  programs). They are kept in the engine's generated image cache, whose ASTC files carry a magic of the encoder's
  settings (`R_BinaryImageAstcMagic`); immutable storage (`glTexStorage2D`).
  The programs' driver binaries are kept in `SDL_GetAndroidCachePath()/openpr06_shaders`, keyed on the driver.
- **SIMD on ARM** (`ID_SSE2NEON`, android/Android.cmake): arm64-v8a compiles the engine's SSE / SSE2 code through
  the app's sse2neon (its submodule `third_party/sse2neon` on the include path, `#include <sse2neon.h>`, NEON), as
  its Doom 3 BFG port does: idSIMD_SSE2 (client, game and renderer modules), the particle math, the interaction cull
  bits and the PNG filters, which upstream builds for x86 only. Min/max keep x86's NaN results
  (`SSE2NEON_PRECISE_MINMAX`).
- **Libraries**: the app's, none vendored here. Its submodules `third_party/RmlUi` (6.3, the version openQ4's
  patches are for), `third_party/jsoncpp` and `third_party/libtess2` are compiled into the engine; openQ4's patches
  (`subprojects/packagefiles/<lib>/*.patch`, what its Meson wraps apply) go on an LF copy in the build tree at
  configure time (`opr06_patched_copy`). zlib: the app's zlib-ng with the zlib API (`ZLIB::ZLIB`, one build for every
  engine; `src/framework/Unzip.h` maps its five `zng_*` names). Ogg and Vorbis are the app's libraries
  (`OGG_LIBRARY`, `VORBISFILE_LIBRARIES`, loaded by the launcher before the engine); stb_vorbis is openQ4's own
  (`subprojects/stb_vorbis`).
- **Host**: the launcher draws the on-screen controls (the built-in touch controls are the SigmaTouch stubs) and gives
  the paths through JNA (`android/src/opr06_launcher.cpp`); `android/src/opr06_engine.cpp` prepares the start, binds
  the on-screen buttons' keys once and answers the launcher's per-frame queries. Controllers
  (`src/sys/sdl3/sdl3_backend.cpp`): the launcher's `gamecontrollerdb.txt` and its SDL hints (as in its other SDL3
  ports), with the on-screen controls shown only their virtual gamepad opens (real pads with them hidden), and the
  virtual gamepad is made again after a joystick subsystem restart dropped it. Upstream's own Android handling
  stays: the background and foreground through SDL's lifecycle events (OpenAL paused with `alcDevicePauseSOFT`,
  the config and a suspend save written, single player paused on the menu on return), the surface's size through
  `SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED`. All of it under `OPR06_APP_LAUNCHER`.
- **ABIs**: arm64-v8a, armeabi-v7a, x86_64 (the app's). The modules are `libgame_<arch>.so` and
  `librenderer-gles_<arch>.so`, `<arch>` the engine's tag: `arm64`, `arm32`, `x64` (`arm32` added here, the tag the
  save-game ABI stamps already used; `meson.build` and `tools/build/android_{elf,cross}.py` know armeabi-v7a).

## The generated parts

`android/cmake/openpr06_targets_<abi>.cmake` (one per ABI) and `android/generated` (the headers Meson generates)
come from configured Meson builds, one per ABI; the wrap dependencies' paths become the app's (see **Libraries**).
A new version of one of them in upstream's wraps = the app's submodule moved to it, and the generator's
`APP_DEPENDENCIES` told. To regenerate after
upstream changes the source lists (Linux or WSL, Android NDK, Python, Meson >= 1.6, Ninja):

```sh
python3 -m venv venv && ./venv/bin/pip install meson ninja
rsync -a --delete --exclude=/.git --exclude=/android --exclude=/build <openPR06>/ src/
# the GL module is off on Android upstream: allow it for the introspection (the tile renderer is built from its
# source list, android/Android.cmake)
sed -i "s/host_system == 'darwin' or host_system == 'android' or platform_backend != 'sdl3'/host_system == 'darwin' or platform_backend != 'sdl3'/" src/meson.build
# per ABI (arm64-v8a, armeabi-v7a, x86_64) a dependency prefix <prefix-abi>: include/SDL3 and include/AL (the
# app's headers), lib/libSDL3.so and lib/libopenal.so (any shared object of that ABI, e.g. an empty one built with
# the NDK's clang), lib/libc++_shared.so (the NDK's), licenses/{sdl3/LICENSE.txt,openal-soft/COPYING,
# android-ndk/NOTICE.toolchain}
for abi in arm64-v8a armeabi-v7a x86_64; do
    python3 src/tools/build/android_cross.py --ndk <ndk> --api 24 --abi $abi --out $abi.ini
    (cd src && ../venv/bin/meson setup ../build-$abi --cross-file ../$abi.ini --buildtype=release -Db_ndebug=true \
        --wrap-mode=forcefallback -Dandroid_deps_root=<prefix-$abi> -Dbuild_renderer_gl=true -Dopenxr=disabled)
    ninja -C build-$abi openq4_version_generated.h openq4_build_id_generated.h \
        openq4_savegame_compat_generated.h openq4_paks_generated.h pak0.pk4 pak1.pk4 pak2.pk4
done
# the ABIs share android/generated (the generator stops if one would write it differently): clear the old output
rm -rf <openPR06>/android/cmake/openpr06_targets_*.cmake <openPR06>/android/generated
for abi in arm64-v8a armeabi-v7a x86_64; do
    python3 <openPR06>/android/tools/gen_cmake_from_meson.py --abi $abi --source src --build build-$abi \
        --deps <prefix-$abi> --out <openPR06>
done
```

`openq4_paks_generated.h` carries the checksums of `pak0.pk4`..`pak2.pk4` built at the same time (the same for
every ABI): the engine refuses other packs, so ship those. The app ships them with `mod.json` (`content/basepr`
of the build) from its submodule `app/src/main/assets/game_files/openpr06` (gitlab.com/sandstranger/openpreydatafiles,
packs in Git LFS): its asset copy puts them in the user folder's `basepr/` (`fs_savepath`). Pack changes = new packs
there, this header and the app's `ASSETS_CURRENT_VERSION` together. Build the packs in Linux: the zlib-ng of
Windows Python compresses differently, so its packs get other MD5s.

