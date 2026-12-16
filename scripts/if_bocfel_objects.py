"""Adjusts two things in Bocfel's compiled objects (env:metalio), leaving the vendored source as it is.

1. Its two 64 KB Unicode->ZSCII tables (unicode.cpp, zero-initialised) go to PSRAM: their sections
   are renamed .ext_ram.bss.*, which the framework's linker script places there
   (CONFIG_SPIRAM_ALLOW_BSS_SEG_EXTERNAL_MEMORY). In internal RAM they took 128 KB that Wi-Fi and
   the display need.

2. Its global constructors run when a story starts instead of at boot. Global constructors run
   before PSRAM is set up (Arduino does that in app_main), when only internal RAM exists, and
   Bocfel's table of game patches (patches.cpp) alone ran it out: bad_alloc, abort at every boot.
   Each object's .init_array entry is removed and its initialiser renamed to a global
   inx_bocfel_init_<file>, which IfEngine::start() calls (BOCFEL_INITIALISERS there, the same list).
"""

import os
import subprocess

Import("env")

OBJECT_DIR = "$BUILD_DIR/src/games/interactive/bocfel"
PSRAM_TABLES = ("unicode_to_zscii", "unicode_to_zscii_q")
# Bocfel files with global constructors (third_party/bocfel/VENDORED.md lists them too).
WITH_CONSTRUCTORS = ("memory", "meta", "options", "patches", "random", "screen", "sound", "stack", "stash",
                     "unicode", "zterp")


def tool(env, name):
    # $OBJCOPY is esptool on this platform: the compiler's own binutils instead.
    cc = env.subst("$CC")
    full = cc[: -len("gcc")] + name if cc.endswith("gcc") else name
    return env.WhereIs(full) or full


def initialiser(env, obj):
    out = subprocess.run([tool(env, "nm"), obj], check=True, capture_output=True, text=True, env=env["ENV"]).stdout
    names = [line.split()[-1] for line in out.splitlines() if "_GLOBAL__sub_I_" in line]
    if len(names) != 1:
        raise RuntimeError(f"{obj}: expected one global initialiser, found {names}")
    return names[0]


def make_fixup(stem):
    def fixup(target, source, env):
        obj = str(target[0])
        command = [tool(env, "objcopy")]
        if stem == "unicode":
            for name in PSRAM_TABLES:
                command += ["--rename-section", f".bss.{name}=.ext_ram.bss.{name}"]
        new = f"inx_bocfel_init_{stem}"
        command += ["--remove-section", ".init_array", "--redefine-sym", f"{initialiser(env, obj)}={new}",
                    "--globalize-symbol", new, obj]
        subprocess.run(command, check=True, env=env["ENV"])

    return fixup


for stem in WITH_CONSTRUCTORS:
    env.AddPostAction(os.path.join(OBJECT_DIR, f"{stem}.cpp.o"), make_fixup(stem))
