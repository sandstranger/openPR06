# openPR06 in the com.mobilerpgpack.phone app

This branch (`android`) builds openPR06 inside the com.mobilerpgpack.phone Android launcher, which builds every
engine it carries with CMake: the top-level `CMakeLists.txt` includes `android/Android.cmake` and is used by the
app only. openPR06's own build stays Meson.

What differs from upstream's Android build:

- **Renderer**: the desktop OpenGL module (`librenderer-gl_arm64.so`, the ARB2 path PREY's interaction programs,
  portals, spirit walk, glow and beams need) instead of the GLES module, on gl4es (OpenGL ES 2.0) or NG-GL4ES
  (OpenGL ES 3.x) through glad (`android/glad`, GLEW's names mapped by `opr06_glew.h`), ANGLE's program cache and
  Swappy frame pacing from the app's AndroidGraphicsLayer (`src/renderer/OpenGL/gl_ContextSDL3.cpp`).
- **Host**: the launcher draws the on-screen controls (the built-in touch controls are the SigmaTouch stubs) and gives
  the paths through JNA (`android/src/opr06_launcher.cpp`); `android/src/opr06_engine.cpp` prepares the start, binds
  the on-screen buttons' keys once and answers the launcher's per-frame queries. All of it under `OPR06_APP_LAUNCHER`.
- **arm64-v8a only.**

## The generated parts

`android/cmake/openpr06_targets.cmake`, `android/third_party` (the wrap dependencies) and `android/generated` (the
headers Meson generates) come from a configured Meson build. To regenerate after upstream changes the source lists
(Linux or WSL, Android NDK, Python, Meson >= 1.6, Ninja):

```sh
python3 -m venv venv && ./venv/bin/pip install meson ninja
rsync -a --exclude=.git <openPR06>/ src/
# the GL module is off on Android upstream: allow it for the introspection
sed -i "s/host_system == 'darwin' or host_system == 'android' or platform_backend != 'sdl3'/host_system == 'darwin' or platform_backend != 'sdl3'/" src/meson.build
# a dependency prefix: include/SDL3 and include/AL (the app's headers), lib/libSDL3.so, lib/libopenal.so (any
# arm64 shared object), lib/libc++_shared.so (the NDK's), licenses/{sdl3/LICENSE.txt,openal-soft/COPYING,
# android-ndk/NOTICE.toolchain}
python3 src/tools/build/android_cross.py --ndk <ndk> --api 24 --out arm64.ini
(cd src && ../venv/bin/meson setup ../build --cross-file ../arm64.ini --buildtype=release -Db_ndebug=true \
    --wrap-mode=forcefallback -Dandroid_deps_root=<prefix> -Dbuild_renderer_gl=true)
ninja -C build openq4_version_generated.h openq4_build_id_generated.h openq4_savegame_compat_generated.h \
    openq4_paks_generated.h pak0.pk4 pak1.pk4 pak2.pk4
python3 <openPR06>/android/tools/gen_cmake_from_meson.py --source src --build build --deps <prefix> --out <openPR06>
```

`openq4_paks_generated.h` carries the checksums of `pak0.pk4`..`pak2.pk4` built at the same time: the engine refuses
other packs, so ship those (in `<PREY folder>/basepr/` or the user folder's `basepr/`).

`android/glad/opr06_glew_names.h` is generated from `glad.h` by `android/tools/gen_glew_names.py`.
