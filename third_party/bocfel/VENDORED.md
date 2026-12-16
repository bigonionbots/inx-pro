# Bocfel (vendored)

Z-machine interpreter by Chris Spiegel, **MIT** (see LICENSE).

- Source: https://github.com/garglk/garglk, directory `terps/bocfel` only (the rest of Gargoyle is GPL and is
  not included).
- Commit: 5dae68538b4d6661c04e93d6f54e9ebf706fcd35 (2026-12-13).
- Files: every `*.cpp` / `*.h` of that directory, and its LICENSE. **Unmodified.**

Built with `ZTERP_GLK`, `ZTERP_GLK_UNIX` (the Glk start-up RemGlk uses) and `ZTERP_GLK_BLORB`, no
`ZTERP_OS_*`, through the wrappers in src/games/interactive: it talks to RemGlk.

## Build adjustments (scripts/if_bocfel_objects.py, on the compiled objects only)

- The global constructors of memory, meta, options, patches, random, screen, sound, stack, stash,
  unicode and zterp run when a story starts (IfEngine::start), not at boot: at boot only internal RAM
  exists, and the patch table alone ran it out. **A new Bocfel with global constructors in other
  files: add them to both lists** (the script's WITH_CONSTRUCTORS, IfEngine.cpp's BOCFEL_INITIALISERS).
- unicode.cpp's two 64 KB tables are placed in PSRAM.
