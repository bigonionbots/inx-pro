"""
Put the statics of this library (Bluepad32 and BTstack) in PSRAM.

Only game mode runs the gamepad stack, yet its zero-initialised statics (~11.6 KB, mostly
Bluepad32's device table) would sit in internal RAM on every boot, where Wi-Fi and the I2S audio
need it. Each object's .bss/.sbss sections are renamed to .ext_ram.bss.* right after it is
compiled; the framework's linker script puts those in PSRAM and ESP-IDF zeroes that region at
startup, so the sources need no change.

Two uses: library.json's extraScript (SCons, this library's environment only), which appends a
call of this file to the C compile command; and that call itself: bss_to_psram.py CC OBJECT (the
binutils sit beside the compiler; the platform's $OBJCOPY is esptool).
"""

import os
import subprocess
import sys


def rename(cc, path):
    prefix = cc[: -len("gcc")] if cc.endswith("gcc") else cc.rsplit("-", 1)[0] + "-"
    objcopy, readelf = prefix + "objcopy", prefix + "readelf"
    out = subprocess.run([readelf, "-SW", path], capture_output=True, text=True, check=True).stdout
    args = []
    for line in out.splitlines():
        parts = line.replace("[ ", "[").split()
        if len(parts) < 2 or not parts[0].startswith("["):
            continue
        name = parts[1]
        if name in (".bss", ".sbss"):
            args += ["--rename-section", f"{name}=.ext_ram.bss.bp32{name}"]
        elif name.startswith(".bss.") or name.startswith(".sbss."):
            args += ["--rename-section", f"{name}=.ext_ram.bss.bp32.{name.split('.', 2)[2]}"]
    if args:
        subprocess.run([objcopy, *args, path], check=True)


if __name__ == "__main__":
    rename(sys.argv[1], sys.argv[2])
else:
    Import("env")  # noqa: F821  (SCons builtin)

    _self = os.path.abspath(os.path.join(env.subst("$PROJECT_DIR"), "third_party", "bluepad32", "inx",  # noqa: F821
                                         "bss_to_psram.py"))
    env.Replace(CCCOM=env["CCCOM"] + f' && "$PYTHONEXE" "{_self}" "$CC" "$TARGET"')  # noqa: F821
