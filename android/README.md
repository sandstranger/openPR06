# openPR06 in the com.mobilerpgpack.phone app

This branch (`android`) builds openPR06 inside the com.mobilerpgpack.phone Android launcher, which builds every
engine it carries with CMake: the top-level `CMakeLists.txt` includes `android/Android.cmake` and is used by the
app only. openPR06's own build stays Meson.

What differs from upstream's Android build:

- **Renderer**: the desktop OpenGL module (`librenderer-gl_<arch>.so`, the ARB2 path PREY's interaction programs,
  portals, spirit walk, glow and beams need) instead of the GLES module, on gl4es (OpenGL ES 2.0) or NG-GL4ES
  (OpenGL ES 3.x) through glad (`android/glad`, GLEW's names mapped by `opr06_glew.h`), ANGLE's program cache and
  Swappy frame pacing from the app's AndroidGraphicsLayer (`src/renderer/OpenGL/gl_ContextSDL3.cpp`). Next to it,
  PREY's own OpenGL ES 3.0 tile renderer (`librenderer-gles_<arch>.so`, `src/renderer/GLES3`, no gl4es), the
  launcher's choice: `android/GLES3_RENDERER.md`.
- **Textures** (`android/etc2`, from the app's Doom 3 BFG port): gl4es reports S3TC whatever the GPU does, so the
  GPU's own support is asked of the GLES library gl4es drives (ANGLE's or the system's). DXT in hardware: DXT goes
  to the GPU as it is. No DXT but ETC2 (always with NG-GL4ES, OpenGL ES 3; with gl4es when the context has it):
  every DXT level is decoded and encoded again as ETC2 with the app's etcpak (NEON), kept in a RAM cache and a disk
  cache (`SDL_GetAndroidCachePath()/openpr06_etc2`). Neither: DXT to gl4es, which decodes it. The textures the game
  decodes itself (TGA and the like) go through the engine's own ETC2 path wherever the GPU takes ETC2, DXT in
  hardware or not (`R_ETC2FormatForUsage`, `image_useETC2` 2 by default: specular and diffuse, opaque ones as RGB8;
  bump maps, cube maps, the 2D/HUD/menu images and nopicmip materials keep RGBA8), encoded by the same etcpak and
  kept in the engine's generated image cache. ETC2 levels are allocated one by one: gl4es turns `glTexStorage` of
  a format it does not know into RGBA.
- **ARB programs** (`android/arbglsl`, `r_arbGlsl` 1 by default): the ARB2 path's vertex and fragment programs get
  GLSL ES of their own (1.00 on gl4es, 3.00 on NG-GL4ES) instead of gl4es' generic ARB conversion and the GLSL
  conversions behind it. glad's pointers of the ARB entry points, the draws, the enables and the program queries are
  replaced after every glad load (`opr06_glew.c`); a draw with a pair of translated programs is a GLSL program of
  gl4es (`// gl4es:direct` on its second line: both forks hand it to the driver as it is), its env and local
  parameters uploaded when they changed, the fixed function's alpha test a variant of the fragment shader. Lone
  programs, the fixed function, the renderer's GLSL programs and what it does not translate stay gl4es'. The GLSL and,
  where gl4es takes them, the driver's program binaries are kept in a RAM cache and a disk cache
  (`SDL_GetAndroidCachePath()/openpr06_shaders`, keyed on the driver for the binaries). The converter is plain
  C++: a host build turns `glprogs/*.vfp` into shaders glslangValidator can check.
- **Tile GPUs** (Mali, Adreno, PowerVR), the classic ARB2 path kept as it is, gl4es / NG-GL4ES underneath:
  - the window's render pass starts with one unscissored, unmasked clear of colour, depth and stencil
    (`RB_SetBuffer`, whatever `r_clear` says) and ends with depth and stencil invalidated before the swap
    (`RB_SwapBuffers`, `glInvalidateFramebuffer`, which both gl4es export), so neither the last frame nor depth and
    stencil travel through memory;
  - no `glFinish` / `glFlush` from the engine (`android/glad/opr06_glew.h`);
  - every 3D view stays in one render pass by default: stencil shadows as retail (`r_useShadowMap` 0: a shadow map's
    framebuffer between a light's draws writes the whole screen back and loads it again), no light grid, and the
    automatic soft particles and heat-haze depth test take no depth copy. Every performance preset says the same
    (`PerformancePreset.cpp`: shadow maps, light grid, bloom, SSAO, tone mapping, HDR target, motion blur, depth of
    field, CRT, post AA off); what the player sets by hand still applies.
- **SIMD on ARM** (`src/sys/sys_sse2neon.h`): arm64-v8a and armeabi-v7a compile the engine's SSE / SSE2 code
  through the app's sse2neon (`third_party/sse2neon`, NEON), as its Doom 3 BFG port does: idSIMD_SSE2 (client,
  game and renderer modules), the particle math, the interaction cull bits and the PNG filters, which upstream builds
  for x86 only. Min/max keep x86's NaN results; ARMv7 takes sse2neon's precise division and square root.
- **Host**: the launcher draws the on-screen controls (the built-in touch controls are the SigmaTouch stubs) and gives
  the paths through JNA (`android/src/opr06_launcher.cpp`); `android/src/opr06_engine.cpp` prepares the start, binds
  the on-screen buttons' keys once and answers the launcher's per-frame queries. Controllers
  (`src/sys/sdl3/sdl3_backend.cpp`): the launcher's `gamecontrollerdb.txt` and its SDL hints (as in its other SDL3
  ports), with the on-screen controls shown only their virtual gamepad opens (real pads with them hidden), and the
  virtual gamepad is made again after a joystick subsystem restart dropped it. Upstream's own Android handling
  stays: the background and foreground through SDL's lifecycle events (OpenAL paused with `alcDevicePauseSOFT`,
  the config and a suspend save written, single player paused on the menu on return), the surface's size through
  `SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED`. All of it under `OPR06_APP_LAUNCHER`.
- **ABIs**: arm64-v8a, armeabi-v7a, x86_64 (the app's). The modules are `libgame_<arch>.so`,
  `librenderer-gl_<arch>.so` and `librenderer-gles_<arch>.so`, `<arch>` the engine's tag: `arm64`, `arm32`, `x64` (`arm32` added here, the tag the
  save-game ABI stamps already used; `meson.build` and `tools/build/android_{elf,cross}.py` know armeabi-v7a).

## The generated parts

`android/cmake/openpr06_targets_<abi>.cmake` (one per ABI), `android/third_party` (the wrap dependencies) and
`android/generated` (the headers Meson generates) come from configured Meson builds, one per ABI. To regenerate after
upstream changes the source lists (Linux or WSL, Android NDK, Python, Meson >= 1.6, Ninja):

```sh
python3 -m venv venv && ./venv/bin/pip install meson ninja
rsync -a --delete --exclude=/.git --exclude=/android --exclude=/build <openPR06>/ src/
# the GL module is off on Android upstream: allow it for the introspection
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
# the ABIs share android/third_party and android/generated (the generator stops if one would write them
# differently): clear the old output first
rm -rf <openPR06>/android/cmake/openpr06_targets_*.cmake <openPR06>/android/third_party <openPR06>/android/generated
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

`android/glad/opr06_glew_names.h` is generated from `glad.h` by `android/tools/gen_glew_names.py`.
