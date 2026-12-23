#!/usr/bin/env python3
"""Generate the Android CMake source lists of openPR06 from a configured Meson build.

The app that embeds openPR06 builds every engine with CMake (externalNativeBuild). openPR06's own build is
Meson: this reads `meson introspect --targets` of an Android configuration of one ABI (tools/build/android_cross.py
--abi, -Dandroid_deps_root=<prefix with SDL3/OpenAL headers>, -Dbuild_renderer_gl=true with the GL module allowed
on Android) and writes, for every target the app builds:

  android/cmake/openpr06_targets_<abi>.cmake  OPR06_<target>_{SOURCES,CXX_OPTIONS,C_OPTIONS,...} lists, the same
                                              names for every ABI (the game and renderer modules as OPR06_GAME and
                                              OPR06_RENDERER_GL, their file name tag in OPR06_MODULE_ARCH, zlib-ng's
                                              architecture libraries in OPR06_ZNG_ARCH_TARGETS)
  android/generated/                          the headers the Meson build generates (version, save compatibility,
                                              content pack table)

The wrap dependencies are not copied: their paths become the app's libraries (APP_DEPENDENCIES: its third_party
submodules, its Ogg and Vorbis, openQ4's own stb_vorbis), the variables android/Android.cmake sets. Ogg and Vorbis
are the app's shared libraries, not targets here.

Run once per ABI the app builds. The ABIs share android/generated: a file one ABI would write differently from what
is there stops the run.

Usage (in the build machine, e.g. WSL):
  gen_cmake_from_meson.py --abi <abi> --source <meson source dir> --build <meson build dir>
                          --deps <android_deps_root> --out <openPR06 checkout>
"""
import argparse
import filecmp
import json
import shutil
from pathlib import Path

# The module file name tag of every ABI (Meson's binary_arch: libgame_<tag>.so, librenderer-gl_<tag>.so).
ABI_MODULE_ARCH = {"arm64-v8a": "arm64", "armeabi-v7a": "arm32", "x86_64": "x64"}
# The app builds the client, the GL renderer module and the game module with everything they link; zlib-ng's
# architecture libraries (which depend on the ABI) are found from the introspection.
TARGETS = [
    "rmlui-core", "jsoncpp", "tess2", "stb_vorbis", "z-ng",
    "openq4-retained-ui", "openq4-text-ingress", "openq4-native-queue", "openpr06_bse", "openq4_imagetools",
    "openq4_render_geo", "openpr06_game_idlib", "openq4_renderer_idlib", "openpr06",
]
HEADER_SUFFIXES = {".h", ".hh", ".hpp", ".hxx", ".inl", ".inc", ".ipp", ".tcc"}
# Dropped flags: Meson's diagnostics and PCH plumbing (the PCH becomes a plain -include), the libc++ selection
# (the NDK's default), the optimisation level and NDEBUG (the app's build type) and the warning switches.
DROP_EXACT = {"-fdiagnostics-color=always", "-fpch-instantiate-templates", "-Winvalid-pch", "-stdlib=libc++",
              "-DNDEBUG", "-fPIC", "-pipe"}
DROP_PREFIX = ("-O", "-W", "-g")


# A wrap dependency's directory (subprojects/<name>, by its name's start) -> where the app has it (android/Android.cmake
# sets the variables); a path under it keeps its place in it. Meson's generated directories of a dependency:
# GENERATED_DEPENDENCIES, the others are dropped (per-target private directories, empty).
APP_DEPENDENCIES = {
    "RmlUi-": "${OPR06_RMLUI_DIR}",
    "jsoncpp-": "${OPR06_JSONCPP_DIR}",
    "libtess2-": "${OPR06_TESS2_DIR}",
    "zlib-ng-": "${OPR06_ZLIBNG_DIR}",
    "stb_vorbis": "${OPR06_ROOT}/subprojects/stb_vorbis",
    "packagefiles": "${OPR06_ROOT}/subprojects/packagefiles",
}
# include directories of the app's Ogg and Vorbis (their sources are not built here)
APP_INCLUDES = {
    ("libogg-", "include"): "${OGG_INCLUDE_DIR}",
    ("libvorbis-", "include"): "${VORBISFILE_INCLUDE_DIRS}",
}
GENERATED_DEPENDENCIES = {
    ("zlib-ng-", ""): "${OPR06_ZLIBNG_GENERATED}",
    ("libogg-", "include"): "${OPR06_OGG_CONFIG_INCLUDE}",
}


def app_dependency(table, name: str, rel: Path):
    for (prefix, sub), value in table.items():
        if name.startswith(prefix) and "/".join(rel.parts) == sub:
            return value
    return None


def cmake_quote(value: str) -> str:
    return '"' + value.replace("\\", "/").replace('"', '\\"') + '"'


class PathMap:
    def __init__(self, source: Path, build: Path, deps: Path, out: Path):
        self.source = source.resolve()
        self.build = build.resolve()
        self.deps = deps.resolve()
        self.out = out
        self.copies: dict[Path, Path] = {}       # file to copy -> destination

    def dep_dir(self, path: Path, base: Path):
        """(dependency root, path relative to it) for a path under <base>/subprojects/<name>, else None."""
        try:
            rel = path.relative_to(base / "subprojects")
        except ValueError:
            return None
        parts = rel.parts
        if not parts:
            return None
        return base / "subprojects" / parts[0], Path(*parts[1:]) if len(parts) > 1 else Path()

    def map(self, path_str: str, is_include: bool = False):
        """The CMake form of an absolute path from the introspection, None to drop it."""
        path = Path(path_str)
        if not path.is_absolute():
            path = (self.build / path).resolve()
        # the dependencies' prefix: SDL3 / OpenAL headers come from the app
        try:
            path.relative_to(self.deps)
            return "${OPR06_APP_DEP_INCLUDES}" if is_include else None
        except ValueError:
            pass
        dep = self.dep_dir(path, self.source)
        if dep is not None:
            root, rel = dep
            include = app_dependency(APP_INCLUDES, root.name, rel)
            if include is not None:
                return include if is_include else None
            for prefix, value in APP_DEPENDENCIES.items():
                if root.name.startswith(prefix):
                    return value + ("/" + "/".join(rel.parts) if rel.parts else "")
            raise SystemExit(f"{path}: a wrap dependency the app does not have (APP_DEPENDENCIES)")
        dep = self.dep_dir(path, self.build)
        if dep is not None:
            root, rel = dep
            return app_dependency(GENERATED_DEPENDENCIES, root.name, rel)
        try:
            rel = path.relative_to(self.build)
            if rel.parts and rel.parts[0].endswith(".p"):
                return None              # Meson's per-target private directory (the PCH)
            return "${OPR06_ROOT}/android/generated" + ("/" + "/".join(rel.parts) if rel.parts else "")
        except ValueError:
            pass
        try:
            rel = path.relative_to(self.source)
            return "${OPR06_ROOT}" + ("/" + "/".join(rel.parts) if rel.parts else "")
        except ValueError:
            return None                  # the NDK's sysroot and other toolchain paths


def split_parameters(params, pmap: PathMap):
    defines, includes, options = [], [], []
    it = iter(params)
    for arg in it:
        if arg == "-include-pch":
            next(it, None)
            options += ["-include", "${OPR06_ROOT}/src/idlib/precompiled.h"]
        elif arg.startswith("-D"):
            if arg not in DROP_EXACT:
                defines.append(arg[2:])
        elif arg.startswith("-I") or arg.startswith("-isystem"):
            value = arg[2:] if arg.startswith("-I") else arg[len("-isystem"):]
            mapped = pmap.map(value, is_include=True)
            if mapped and mapped not in includes:
                includes.append(mapped)
        elif arg in DROP_EXACT or arg.startswith(DROP_PREFIX):
            continue
        elif arg == "-include":
            header = next(it, None)
            mapped = pmap.map(header) if header else None
            if mapped:
                options += ["-include", mapped]
        else:
            options.append(arg)
    return defines, includes, options


def cmake_var(name: str) -> str:
    return "OPR06_" + name.replace("-", "_").replace(".", "_").upper()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--abi", choices=sorted(ABI_MODULE_ARCH), required=True)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--build", type=Path, required=True)
    parser.add_argument("--deps", type=Path, required=True)
    parser.add_argument("--out", type=Path, required=True)
    args = parser.parse_args()

    pmap = PathMap(args.source, args.build, args.deps, args.out)
    targets = {t["name"]: t for t in json.load(open(args.build / "meson-info" / "intro-targets.json"))}

    arch = ABI_MODULE_ARCH[args.abi]
    zng_arch = sorted(n for n, t in targets.items()
                      if t.get("subproject") == "zlib-ng" and t["type"] == "static library" and n != "z-ng")
    # target name -> CMake variable prefix
    wanted = {n: cmake_var(n) for n in TARGETS}
    wanted.update({n: "OPR06_ZNG_ARCH_" + cmake_var(n)[len("OPR06_"):] for n in zng_arch})
    wanted["renderer-gl_" + arch] = "OPR06_RENDERER_GL"
    wanted["game_" + arch] = "OPR06_GAME"

    lines = [f"# Generated by android/tools/gen_cmake_from_meson.py from openPR06's Meson build (Android {args.abi}).",
             "# Do not edit: regenerate after the Meson source lists change.", "",
             f"set(OPR06_MODULE_ARCH {cmake_quote(arch)})",
             "set(OPR06_ZNG_ARCH_TARGETS" + "".join(" " + cmake_quote(n) for n in zng_arch) + ")", ""]
    for name, var in wanted.items():
        if name not in targets:
            raise SystemExit(f"{args.build}: no Meson target {name!r} (is it configured for {args.abi}?)")
        target = targets[name]
        sources = []
        per_lang = {}
        for group in target["target_sources"]:
            if "language" not in group:
                continue
            lang = {"cpp": "CXX", "c": "C"}[group["language"]]
            for src in group["sources"] + group.get("generated_sources", []):
                mapped = pmap.map(src)
                if mapped is None:
                    raise SystemExit(f"{name}: source outside the tree: {src}")
                sources.append(mapped)
                srcpath = Path(src) if Path(src).is_absolute() else (pmap.build / src)
                if mapped.startswith("${OPR06_ROOT}/android/"):
                    pmap.copies[srcpath.resolve()] = args.out / mapped[len("${OPR06_ROOT}/"):]
            per_lang[lang] = split_parameters(group["parameters"], pmap)
        lines.append(f"set({var}_SOURCES")
        lines += ["    " + cmake_quote(s) for s in sources]
        lines.append(")")
        for lang, (defines, includes, options) in sorted(per_lang.items()):
            for suffix, values in (("DEFINES", defines), ("INCLUDES", includes), ("OPTIONS", options)):
                lines.append(f"set({var}_{lang}_{suffix}")
                lines += ["    " + cmake_quote(v) for v in values]
                lines.append(")")
        lines.append("")

    # the headers Meson generates at the top of the build directory
    for path in pmap.build.glob("*.h"):
        pmap.copies[path] = args.out / "android" / "generated" / path.name

    # every ABI writes the same shared files; one that differs means the trees need per-ABI copies
    for src, dest in sorted(pmap.copies.items()):
        if dest.exists() and not filecmp.cmp(src, dest, shallow=False):
            other = sorted(p.name for p in (args.out / "android" / "cmake").glob("openpr06_targets_*.cmake")
                           if p.name != f"openpr06_targets_{args.abi}.cmake")
            if other:
                raise SystemExit(f"{dest} differs for {args.abi} from the copy {', '.join(other)} wrote")
    for src, dest in sorted(pmap.copies.items()):
        dest.parent.mkdir(parents=True, exist_ok=True)
        shutil.copyfile(src, dest)

    out_cmake = args.out / "android" / "cmake" / f"openpr06_targets_{args.abi}.cmake"
    out_cmake.parent.mkdir(parents=True, exist_ok=True)
    out_cmake.write_text("\n".join(lines) + "\n", newline="\n")
    print(f"wrote {out_cmake} ({len(wanted)} targets), copied {len(pmap.copies)} files")


if __name__ == "__main__":
    main()
