#!/usr/bin/env python3
"""Package the PC tool that builds the Android game pack ("Castle Coop Android Pack Builder").

It is the fallback for when building on the Android device itself does not work: the PC unpacks
the player's packages, recompiles them and compiles the game pack for ARM64 Android, then the
player copies the CastleCoop folder it makes to the device. The Android app imports the pack from
there (GameBuilder.importFromGameFolder).

The game pack links against the Android app's own libraries, so the kit is taken from the very
APK it is meant for: its builder kit (assets/kit.zip) and its librex*.so / libc++_shared.so. The
compiler is the official LLVM release of the same version as the clang in the APK (21.1.8), so the
pack comes out the same as one built on the device. Nothing in the package comes from the game.

  python3 scripts/make_pc_android_builder.py --host windows --apk castle-coop.apk \\
      --llvm llvm-win --rexglue rexglue-sdk/out/win-amd64/rexglue.exe \\
      --builder out/win-app/hod_builder.exe --out out/pc-android-builder-windows

--llvm is an unpacked LLVM release: bin/clang(-21|.exe), bin/lld or bin/ld.lld.exe, LICENSE.TXT.
On Linux the libraries lld needs beyond the base system (libxml2, ICU) are copied next to it.
"""
import argparse
import pathlib
import shutil
import subprocess
import sys
import zipfile

ROOT = pathlib.Path(__file__).resolve().parent.parent
TARGET = "android-arm64"
sys.path.insert(0, str(ROOT / "scripts"))
from make_builder_kit import ABI_LIBS, abi_id  # noqa: E402


def kit_txt(abi: str) -> str:
    return f"target={TARGET}\nabi={abi}\n"


def bundle_linux_libs(binary: pathlib.Path, lib_dir: pathlib.Path, wanted: tuple[str, ...]) -> None:
    """Copies the shared libraries of `binary` whose names start with `wanted` and points the
    binary's run path at them."""
    out = subprocess.run(["ldd", str(binary)], check=True, capture_output=True, text=True).stdout
    lib_dir.mkdir(parents=True, exist_ok=True)
    for line in out.splitlines():
        parts = line.split("=>")
        if len(parts) != 2:
            continue
        name = parts[0].strip()
        path = parts[1].split("(")[0].strip()
        if name.startswith(wanted) and path:
            shutil.copy2(path, lib_dir / name)
            # Libraries that need each other (libxml2 -> ICU) find each other next to them.
            subprocess.run(["patchelf", "--set-rpath", "$ORIGIN", str(lib_dir / name)], check=True)
    rel = shutil.os.path.relpath(lib_dir, binary.parent)
    subprocess.run(["patchelf", "--set-rpath", "$ORIGIN" if rel == "." else f"$ORIGIN/{rel}",
                    str(binary)], check=True)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", choices=("linux", "windows"), required=True)
    ap.add_argument("--apk", type=pathlib.Path, required=True, help="the Android app the pack is for")
    ap.add_argument("--llvm", type=pathlib.Path, required=True, help="unpacked LLVM 21.1.8 release")
    ap.add_argument("--rexglue", type=pathlib.Path, required=True, help="rexglue for the PC")
    ap.add_argument("--builder", type=pathlib.Path, required=True, help="hod_builder for the PC")
    ap.add_argument("--out", type=pathlib.Path, required=True)
    a = ap.parse_args()
    win = a.host == "windows"
    exe = ".exe" if win else ""
    out = a.out
    if out.exists():
        shutil.rmtree(out)
    tools = out / "tools"
    kit = out / "kit"
    tools.mkdir(parents=True)

    # The app's kit and libraries, straight from the APK.
    with zipfile.ZipFile(a.apk) as apk:
        libs = {n: apk.read(f"lib/arm64-v8a/{n}") for n in ABI_LIBS}
        kit_zip = apk.read("assets/kit.zip")
        version = None
        try:
            version = apk.read("assets/abi.txt").decode().strip()
        except KeyError:
            pass
    tmp_zip = out / "kit.zip"
    tmp_zip.write_bytes(kit_zip)
    with zipfile.ZipFile(tmp_zip) as z:
        z.extractall(kit)
    tmp_zip.unlink()
    (kit / "bin").mkdir()
    for name, data in libs.items():
        (kit / "bin" / name).write_bytes(data)
    abi = abi_id(libs)
    if version and version != abi:
        raise SystemExit(f"the APK says abi {version}, its libraries hash to {abi}")
    (kit / "kit.txt").write_text(kit_txt(abi))

    # The compiler: the same clang and lld version as the APK's, built for the PC.
    llvm = kit / "llvm"
    (llvm / "bin").mkdir(parents=True)
    if win:
        shutil.copy2(a.llvm / "bin" / "clang.exe", llvm / "bin" / "clang.exe")
        shutil.copy2(a.llvm / "bin" / "ld.lld.exe", llvm / "bin" / "ld.lld.exe")
    else:
        shutil.copy2(a.llvm / "bin" / "clang-21", llvm / "bin" / "clang")
        shutil.copy2(a.llvm / "bin" / "lld", llvm / "bin" / "ld.lld")
        bundle_linux_libs(llvm / "bin" / "ld.lld", llvm / "lib", ("libxml2", "libicu"))
    for lic in ("LICENSE.TXT", "LICENSE.txt"):
        if (a.llvm / lic).is_file():
            shutil.copy2(a.llvm / lic, llvm / "LICENSE.TXT")

    # plan.txt: the device's plan, with the PC's compiler and the app libraries from kit/bin.
    plan = (kit / "plan.txt").read_text()
    plan = plan.replace("{BIN}/libclang.so", "{KIT}/llvm/bin/clang" + exe)
    plan = plan.replace("{BIN}/liblld.so", "{KIT}/llvm/bin/ld.lld" + exe)
    plan = plan.replace("{BIN}/", "{KIT}/bin/")
    plan = plan.replace(f"# hod_builder plan for {TARGET}", f"# hod_builder plan for {TARGET}, built on a {a.host} PC")
    if "{BIN}" in plan:
        raise SystemExit("plan.txt still uses {BIN}")
    (kit / "plan.txt").write_text(plan)

    # The builder and the recompiler.
    shutil.copy2(a.builder, tools / ("hod_builder" + exe))
    shutil.copy2(a.rexglue, tools / ("rexglue" + exe))
    if win:
        for dll in sorted(a.rexglue.parent.glob("*.dll")):
            shutil.copy2(dll, tools / dll.name)
    else:
        # rexglue loads some SDK modules at run time (rexfilesystem, ...), so take all of them.
        for so in sorted(a.rexglue.parent.glob("librex*.so")):
            shutil.copy2(so, tools / so.name)
            subprocess.run(["patchelf", "--set-rpath", "$ORIGIN", str(tools / so.name)], check=True)
        subprocess.run(["patchelf", "--set-rpath", "$ORIGIN", str(tools / "rexglue")], check=True)

    # How to start it.
    if win:
        script = (ROOT / "scripts" / "pc_android_builder" / "Build Android game.bat").read_text()
        (out / "Build Android game.bat").write_text(script.replace("\r\n", "\n").replace("\n", "\r\n"))
    else:
        dst = out / "build-android-game.sh"
        shutil.copy2(ROOT / "scripts" / "pc_android_builder" / "build-android-game.sh", dst)
        dst.chmod(0o755)
    readme = (ROOT / "scripts" / "pc_android_builder" / "README.txt").read_text()
    readme = readme.replace("{ABI}", abi)
    (out / "README.txt").write_text(readme.replace("\n", "\r\n") if win else readme)
    print(f"{out}: abi {abi}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
