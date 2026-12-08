#!/usr/bin/env python3
"""Assemble the builder kit: everything hod_builder needs besides the player's game files.

The kit holds only our own code and the SDK: headers, the libraries the game pack links against,
the hook sources, the manifest template and plan.txt (how to call the compiler). Nothing in it
comes from the game, so it can ship with the app.

  python3 scripts/make_builder_kit.py --platform linux \
      --sdk /path/to/rexglue-sdk --sdk-build /path/to/build/rexglue-sdk \
      --sdk-libs /path/to/rexglue-sdk/out/linux-amd64 --out kit-linux

plan.txt keys (values may use {KIT} {WORK} {OUT}; {NAME} in ldflags is the library name):
  cxx, cxxflags, ld, ldflags, lib_prefix, lib_suffix
"""
import argparse
import hashlib
import pathlib
import shutil

ROOT = pathlib.Path(__file__).resolve().parent.parent

DEFINES = '-DIMGUI_USER_CONFIG=\\"rex/ui/imgui_config.h\\" -DREX_PHYSICAL_OFFSET_IN_CODE=0'
INCLUDES = "-I{KIT}/include -I{KIT}/include/imgui -I{KIT}/include/simde -I{KIT}/include/simde/simde"
COMMON = "-O3 -DNDEBUG -std=gnu++23 -fPIC -fvisibility=hidden -fasynchronous-unwind-tables -g0"

# Libraries every game module links against, in link order.
STATIC_LIBS = ["rexxenos", "xxhash"]
SHARED_LIBS = ["rexxam", "rexxbdm", "rexapp", "rexkernel", "rexppc", "rexbase"]

PLATFORMS = {
    "linux": {
        "cxx": "clang++-20",
        "arch": "-mcmodel=large -msse4.1",
        "ld": "clang++-20 -fPIC -O3 --ld-path=ld.lld-20 -Wl,--no-relax -shared",
        "soname": "-Wl,-soname,lib{NAME}.so",
        "rpath": "-Wl,-rpath,$ORIGIN",
        "lib_prefix": "lib",
        "lib_suffix": ".so",
        "static": "{KIT}/lib/lib%s.a",
        "shared": "{KIT}/lib/lib%s.so",
    },
    # On the device clang and lld ship as libclang.so and liblld.so in the app's native library
    # folder ({BIN}), the only place an app may start programs from. --driver-mode stands in for
    # the clang++ name; our lld build treats the name liblld.so as ld.lld. The SDK's own libraries
    # are the app's, also in {BIN}.
    # The published Linux app (Steam Deck): the kit brings its own clang and lld (official LLVM
    # release) and a sysroot (glibc and libstdc++ headers and link libraries), because SteamOS has
    # no compiler or headers. The pack is built on the machine that runs it, so it is compiled for
    # that CPU. The SDK libraries are the app's own, in {BIN}.
    "linux-x64": {
        "cxx": "{KIT}/llvm/bin/clang --driver-mode=g++ --target=x86_64-linux-gnu "
               "--sysroot={KIT}/sysroot -resource-dir={KIT}/llvm/lib/clang/21",
        "arch": "-mcmodel=large -march=native",
        "ld": "{KIT}/llvm/bin/clang --driver-mode=g++ --target=x86_64-linux-gnu "
              "--sysroot={KIT}/sysroot -resource-dir={KIT}/llvm/lib/clang/21 "
              "--ld-path={KIT}/llvm/bin/ld.lld -fPIC -O3 -Wl,--no-relax -shared -Wl,--build-id=sha1",
        "soname": "-Wl,-soname,lib{NAME}.so",
        "rpath": "-Wl,-rpath,$ORIGIN",
        "lib_prefix": "lib",
        "lib_suffix": ".so",
        "static": "{KIT}/lib/lib%s.a",
        "shared": "{BIN}/lib%s.so",
    },
    "android-arm64": {
        "cxx": "{BIN}/libclang.so --driver-mode=g++ --target=aarch64-none-linux-android29 "
               "--sysroot={KIT}/sysroot -resource-dir={KIT}/clang",
        "arch": "-DANDROID -funwind-tables -fno-stack-protector -D_FORTIFY_SOURCE=2 "
                "-march=armv8.2-a+rcpc+dotprod -mtune=cortex-a76",
        "ld": "{BIN}/libclang.so --driver-mode=g++ --target=aarch64-none-linux-android29 "
              "--sysroot={KIT}/sysroot -resource-dir={KIT}/clang --ld-path={BIN}/liblld.so -fPIC -O3 -shared "
              "-Wl,--build-id=sha1 -Wl,--no-rosegment -Wl,--no-undefined -Wl,--gc-sections",
        "soname": "-Wl,-soname,lib{NAME}.so",
        "rpath": "",
        "lib_prefix": "lib",
        "lib_suffix": ".so",
        "static": "{KIT}/lib/lib%s.a",
        "shared": "{BIN}/lib%s.so",
        "extra_libs": "{BIN}/libc++_shared.so -latomic -lm",
    },
}


# The app libraries a game pack links against. Their hash is the pack's abi: a pack only loads in
# an app whose libraries are these exact files (the Android app checks it, GameBuilder.packFits).
ABI_LIBS = ("librexxam.so", "librexxbdm.so", "librexapp.so", "librexkernel.so", "librexppc.so",
            "librexbase.so", "libc++_shared.so")
# The Linux app uses the system libstdc++, so only the SDK libraries count.
LINUX_ABI_LIBS = ABI_LIBS[:-1]


def abi_id(libs: dict, names: tuple = ABI_LIBS) -> str:
    """libs: file name -> contents, for every name in names."""
    h = hashlib.sha256()
    for name in names:
        h.update(name.encode() + b"\0")
        h.update(hashlib.sha256(libs[name]).digest())
    return h.hexdigest()[:16]


def copy_headers(src: pathlib.Path, dst: pathlib.Path) -> None:
    for f in src.rglob("*"):
        if f.is_file() and f.suffix in (".h", ".hpp", ".hxx", ".inl", ".inc"):
            t = dst / f.relative_to(src)
            t.parent.mkdir(parents=True, exist_ok=True)
            shutil.copy2(f, t)


def add_android_toolchain(out: pathlib.Path, ndk: pathlib.Path, resource: pathlib.Path) -> None:
    """The part of the NDK sysroot and clang resources that compiling and linking the pack use."""
    if not ndk or not resource:
        raise SystemExit("android-arm64 needs --ndk and --clang-resource")
    prebuilt = ndk / "toolchains" / "llvm" / "prebuilt" / "linux-x86_64"
    sysroot = prebuilt / "sysroot"
    copy_headers(sysroot / "usr" / "include", out / "sysroot" / "usr" / "include")
    # C++ headers have no extension (<vector>), so copy that folder whole.
    shutil.copytree(sysroot / "usr" / "include" / "c++", out / "sysroot" / "usr" / "include" / "c++",
                    dirs_exist_ok=True)
    arch = sysroot / "usr" / "lib" / "aarch64-linux-android"
    dst = out / "sysroot" / "usr" / "lib" / "aarch64-linux-android"
    (dst / "29").mkdir(parents=True)
    for f in ("crtbegin_so.o", "crtend_so.o", "libc.so", "libm.so", "libdl.so", "liblog.so", "libc++.so"):
        shutil.copy2(arch / "29" / f, dst / "29" / f)
    for f in ("libc++_shared.so", "libc++abi.a"):
        shutil.copy2(arch / f, dst / f)
    # Clang's own headers (stddef.h, arm_neon.h, ...) and the runtime pieces the driver links.
    copy_headers(resource / "include", out / "clang" / "include")
    ndk_rt = next((prebuilt / "lib" / "clang").iterdir()) / "lib" / "linux"
    rt = out / "clang" / "lib" / "linux"
    (rt / "aarch64").mkdir(parents=True)
    shutil.copy2(ndk_rt / "libclang_rt.builtins-aarch64-android.a", rt)
    for f in ("libunwind.a", "libatomic.a"):
        shutil.copy2(ndk_rt / "aarch64" / f, rt / "aarch64" / f)


# Debian/Ubuntu packages whose files make the Linux sysroot: C library, kernel headers, libstdc++
# headers and the GCC start files and support library. The ones the SDK was built against.
LINUX_SYSROOT_PACKAGES = ("libc6-dev", "linux-libc-dev", "libc6", "libgcc-s1", "libstdc++6")
LINUX_SYSROOT_SKIP = ("/usr/share/", "/usr/lib/x86_64-linux-gnu/gconv/", "/usr/bin/", "/usr/sbin/",
                      "/sbin/", "/bin/", "/etc/", "/usr/libexec/", "/usr/lib/x86_64-linux-gnu/audit/")


def add_linux_toolchain(out: pathlib.Path, llvm: pathlib.Path, gcc_version: str) -> None:
    """Bundled clang/lld (official LLVM release) and a sysroot taken from the build machine."""
    import subprocess
    if not llvm:
        raise SystemExit("linux-x64 needs --llvm (an unpacked LLVM 21 release)")
    sysroot = out / "sysroot"
    pkgs = LINUX_SYSROOT_PACKAGES + (f"libstdc++-{gcc_version}-dev", f"libgcc-{gcc_version}-dev")
    files = subprocess.run(["dpkg", "-L", *pkgs], check=True, capture_output=True,
                           text=True).stdout.split()
    for f in files:
        src = pathlib.Path(f)
        if any(f.startswith(p) for p in LINUX_SYSROOT_SKIP) or (src.is_dir() and not src.is_symlink()):
            continue
        name = src.name
        # Leave out the sanitizer, LTO and static C++ runtime pieces the pack never links.
        if any(name.startswith(p) for p in ("libasan", "libtsan", "liblsan", "libubsan", "libhwasan",
                                            "liblto", "libgomp", "libitm", "libquadmath", "libatomic",
                                            "libstdc++fs", "libstdc++exp", "libsupc++")) or \
                name in ("libstdc++.a", "libc.a", "libm.a", "libm-2.39.a", "libmvec.a", "libresolv.a",
                         "libpthread.a", "librt.a", "libdl.a", "libanl.a", "libBrokenLocale.a",
                         "libutil.a", "libg.a", "libmcheck.a", "libc_malloc_debug.so") or \
                "/plugin/" in f or "/install-tools/" in f or name.endswith(".py"):
            continue
        if not (src.exists() or src.is_symlink()):
            continue
        dst = sysroot / f.lstrip("/")
        dst.parent.mkdir(parents=True, exist_ok=True)
        if src.is_symlink():
            target = src.readlink()
            if target.is_absolute():
                target = pathlib.Path(shutil.os.path.relpath(sysroot / str(target).lstrip("/"), dst.parent))
            if dst.is_symlink() or dst.exists():
                dst.unlink()
            dst.symlink_to(target)
        else:
            shutil.copy2(src, dst)
    # Merged /usr: /lib and /lib64 are links into usr in the sysroot as on the host.
    for link, target in (("lib", "usr/lib"), ("lib64", "usr/lib64")):
        p = sysroot / link
        if not p.exists():
            if (sysroot / target).exists():
                p.symlink_to(target)
    # The libc.so and libm.so linker scripts name absolute paths, which lld looks up in the sysroot.
    tc = out / "llvm"
    (tc / "bin").mkdir(parents=True)
    shutil.copy2(llvm / "bin" / "clang-21", tc / "bin" / "clang")
    shutil.copy2(llvm / "bin" / "lld", tc / "bin" / "ld.lld")
    for b in ("clang", "ld.lld"):
        subprocess.run(["strip", "--strip-unneeded", str(tc / "bin" / b)], check=True)
    res = tc / "lib" / "clang" / "21"
    copy_headers(llvm / "lib" / "clang" / "21" / "include", res / "include")
    for lic in ("LICENSE.TXT", "LICENSE.txt"):
        if (llvm / lic).is_file():
            shutil.copy2(llvm / lic, tc / "LICENSE.TXT")
    # lld needs libxml2 and ICU, which SteamOS may not have in the same versions.
    out_ldd = subprocess.run(["ldd", str(tc / "bin" / "ld.lld")], check=True, capture_output=True,
                             text=True).stdout
    libdir = tc / "lib"
    for line in out_ldd.splitlines():
        parts = line.split("=>")
        if len(parts) == 2 and parts[0].strip().startswith(("libxml2", "libicu", "liblzma")):
            path = parts[1].split("(")[0].strip()
            shutil.copy2(path, libdir / parts[0].strip())
            subprocess.run(["patchelf", "--set-rpath", "$ORIGIN", str(libdir / parts[0].strip())], check=True)
    subprocess.run(["patchelf", "--set-rpath", "$ORIGIN/../lib", str(tc / "bin" / "ld.lld")], check=True)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--platform", choices=PLATFORMS, required=True)
    ap.add_argument("--sdk", type=pathlib.Path, required=True, help="rexglue-sdk source tree")
    ap.add_argument("--sdk-build", type=pathlib.Path, required=True,
                    help="the SDK's build folder (holds include/rex/version.h)")
    ap.add_argument("--sdk-libs", type=pathlib.Path, required=True, help="built SDK libraries")
    ap.add_argument("--out", type=pathlib.Path, required=True)
    ap.add_argument("--ndk", type=pathlib.Path, help="Android NDK (android-arm64)")
    ap.add_argument("--clang-resource", type=pathlib.Path,
                    help="resource folder of the clang that runs on the device (lib/clang/<ver>); "
                         "its headers must come from that same clang build")
    ap.add_argument("--llvm", type=pathlib.Path, help="linux-x64: unpacked LLVM 21 release")
    ap.add_argument("--gcc-version", default="13", help="linux-x64: libstdc++ the SDK was built with")
    ap.add_argument("--abi-libs", type=pathlib.Path,
                    help="android-arm64: the app's libraries as they go into the APK; their hash "
                         "goes in kit.txt (abi=) and every pack's stamp")
    a = ap.parse_args()
    p = PLATFORMS[a.platform]
    out = a.out
    if out.exists():
        shutil.rmtree(out)
    inc = out / "include"
    copy_headers(a.sdk / "include", inc)
    copy_headers(a.sdk_build / "include", inc)
    copy_headers(a.sdk / "thirdparty" / "imgui", inc / "imgui")
    copy_headers(a.sdk / "thirdparty" / "simde" / "simde", inc / "simde" / "simde")

    src = out / "src"
    src.mkdir(parents=True)
    for name in ("game_entry.cpp", "hod_hooks.cpp"):
        shutil.copy2(ROOT / "src" / name, src / name)
    shutil.copy2(a.sdk / "cmake" / "rexglue_host_alloc_stub.cpp", src / "rexglue_host_alloc_stub.cpp")
    shutil.copy2(ROOT / "hod_manifest.toml", out / "hod_manifest.toml")

    lib = out / "lib"
    lib.mkdir()
    for n in STATIC_LIBS:
        shutil.copy2(a.sdk_libs / f"lib{n}.a", lib)
    if p["shared"].startswith("{KIT}"):
        for n in SHARED_LIBS:
            shutil.copy2(a.sdk_libs / f"lib{n}.so", lib)
    if a.platform == "android-arm64":
        add_android_toolchain(out, a.ndk, a.clang_resource)
    if a.platform == "linux-x64":
        add_linux_toolchain(out, a.llvm, a.gcc_version)

    libs = " ".join([p["static"] % n for n in STATIC_LIBS] + [p["shared"] % n for n in SHARED_LIBS])
    plan = [
        f"# hod_builder plan for {a.platform}",
        f"cxx={p['cxx']}",
        f"cxxflags={DEFINES} {INCLUDES} {COMMON} {p['arch']}".rstrip(),
        f"ld={p['ld']}",
        f"ldflags={p['soname']} {p['rpath']} {libs} {p.get('extra_libs', '')}".replace("  ", " ").rstrip(),
        f"lib_prefix={p['lib_prefix']}",
        f"lib_suffix={p['lib_suffix']}",
    ]
    (out / "plan.txt").write_text("\n".join(plan) + "\n")
    kit_txt = f"target={a.platform}\n"
    if a.abi_libs:
        names = LINUX_ABI_LIBS if a.platform.startswith("linux") else ABI_LIBS
        kit_txt += f"abi={abi_id({n: (a.abi_libs / n).read_bytes() for n in names}, names)}\n"
    (out / "kit.txt").write_text(kit_txt)
    print(f"kit written to {out}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
