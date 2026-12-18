"""Guard Metalio's SdFat 2.3.1 dispatch layer, including inline FsFile calls.

Only the environment-local PlatformIO dependency is instrumented. Check the
original sources so a dependency update must be reviewed for new entry points.
"""
import hashlib
import re
from pathlib import Path

Import("env")

sources = {
    "FsFile.cpp": "bf8210f6542431730dc3397726b0f27d646bfac1efbf31297efbf0f424f95dbd",
    "FsFile.h": "4c77e48772c707876f56c48ab71dbfb0b66f4de12375ead237c8d929d7755126",
    "FsVolume.cpp": "cd4136d1e2ba7cfae528c0e82f7a00dc12a8aeb41df14b82e5f9c6365dc1ffba",
    "FsVolume.h": "42e3c1190604325e06f49c6b5ba195a36ecb44810303bf515da47b4a26a5dfd1",
}

# Guard the dispatch to FAT/exFAT. Pure handle getters need no card access.
methods = set("""
    attrib contiguousRange exists fgets getAccessDateTime getCreateDateTime
    getModifyDateTime getName isBusy ls peek preAllocate printAccessDateTime
    printCreateDateTime printField printFileSize printModifyDateTime printName
    read remove rename rewind seekSet sync timestamp truncate write close mkdir
    open openCwd openNext openRoot rmdir begin chdir end freeClusterCount
""".split())
failure = {"bool": "false", "int": "-1", "int32_t": "-1", "size_t": "0",
           "FsFile": "{}", "uint8_t*": "nullptr", "void": ""}
definition = re.compile(
    r"^ *(\w+\*?) (?:\w+::)?(\w+)\([^;{}]*?\)(?: const)? \{$",
    re.MULTILINE)
include = '#include "SdIoMutex.h"  // Inx Metalio\n'
guard = "\n  SdIoMutex::Lock inxLock;\n  if (SdIoMutex::rawAccess()) return"


def protect(match):
    result, name = match.groups()
    if name not in methods:
        return match[0]
    value = failure[result]
    return match[0] + guard + (" " + value if value else "") + ";"


root = Path(env.subst("$PROJECT_LIBDEPS_DIR/$PIOENV")) / "SdFat/src/FsLib"
expected = {"FsFile.cpp": 10, "FsFile.h": 36, "FsVolume.cpp": 4, "FsVolume.h": 17}
for filename, digest in sources.items():
    path = root / filename
    if path.resolve() != path.absolute():
        raise RuntimeError(f"Metalio requires an environment-local SdFat copy: {path}")
    installed = path.read_text()
    original = re.sub(re.escape(guard) + r"[^;]*;", "", installed.removeprefix(include))
    if hashlib.sha256(original.encode()).hexdigest() != digest:
        raise RuntimeError(f"Review Metalio SD guards for changed {path}")
    guarded = include + definition.sub(protect, original)
    if guarded.count(guard) != expected[filename]:
        raise RuntimeError(f"Missing Metalio SD guards in {path}")
    if installed != guarded:
        path.write_text(guarded)
