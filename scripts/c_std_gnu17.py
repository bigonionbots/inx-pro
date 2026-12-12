"""
Compile C sources as gnu17 (Metalio env).

ESP-IDF 6.1's GCC 15 and Arduino-ESP32 4.0's C flags select gnu23, where `bool` is a
keyword. QRCode's qrcode.h still does `typedef unsigned char bool;`, which C23 rejects.
The framework adds its CFLAGS after extra scripts run, so the standard is swapped per
.c file as it is built (project and libraries); C++ is unaffected.
"""

Import("env")  # noqa: F821  (SCons builtin)


def _gnu17(env, node):
    flags = [f for f in env.get("CFLAGS", []) if not (isinstance(f, str) and f.startswith("-std=gnu2"))]
    # One node, not the NodeList env.Object() returns: later middlewares (the ESP-IDF build used for
    # custom_sdkconfig) call node.srcnode() on it.
    return env.Object(node, CFLAGS=flags + ["-std=gnu17"])[0]


env.AddBuildMiddleware(_gnu17, "*.c")  # noqa: F821
