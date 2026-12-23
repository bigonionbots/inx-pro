"""Puts epdiy's waveform-trim scratch table in PSRAM (env:metalio), leaving freeink-sdk as it is.

my_waveform_trim() (freeink-sdk/libs/display/epdiy/src/waveforms/my_waveform_trim.c) builds each
trimmed waveform in a function-local static, seqs[16][16]: 17 KB of zero-initialised internal RAM
that is only touched while a waveform is being built. Since the Bluetooth Classic libraries joined
the image, internal DMA-capable RAM at Wi-Fi start fell from ~84 KB to ~67 KB, and with the web
server running the station had ~4 KB left: it joined and got an address, then dropped every packet
(no ping, no page). Moving this table gives the 17 KB back.

After the object is compiled its .bss.seqs.* section is renamed .ext_ram.bss.*, which the
framework's linker script places in PSRAM (CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY); ESP-IDF
zeroes that region at startup. The build fails if the section is missing, so an SDK update that
renames or removes the table gets looked at.
"""

import hashlib
import os
import subprocess

Import("env")  # noqa: F821  (SCons builtin)

EPDIY = os.path.join(env.subst("$PROJECT_DIR"), "freeink-sdk", "libs", "display", "epdiy")  # noqa: F821
# PlatformIO builds a library in $BUILD_DIR/lib<first 3 hex of sha1(its path)>/<its folder name>.
LIB_DIR = "lib" + hashlib.sha1(EPDIY.encode()).hexdigest()[:3]
OBJECT = os.path.join("$BUILD_DIR", LIB_DIR, "epdiy", "waveforms", "my_waveform_trim.c.o")


def tool(env, name):
    # $OBJCOPY is esptool on this platform: the compiler's own binutils instead.
    cc = env.subst("$CC")
    full = cc[: -len("gcc")] + name if cc.endswith("gcc") else name
    return env.WhereIs(full) or full


def move_scratch(target, source, env):
    obj = str(target[0])
    out = subprocess.run([tool(env, "readelf"), "-SW", obj], check=True, capture_output=True, text=True,
                         env=env["ENV"]).stdout
    sections = [part for line in out.splitlines() for part in line.replace("[ ", "[").split()[1:2]
                if line.lstrip().startswith("[")]
    args = []
    for name in sections:
        if name.startswith(".bss.seqs"):
            args += ["--rename-section", f"{name}=.ext_ram.bss.epdiy_trim{name[len('.bss'):]}"]
    if not args:
        raise RuntimeError(f"{obj}: no .bss.seqs section; check my_waveform_trim.c after the SDK update")
    subprocess.run([tool(env, "objcopy"), *args, obj], check=True, env=env["ENV"])


env.AddPostAction(OBJECT, move_scratch)  # noqa: F821
