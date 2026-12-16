# RemGlk (vendored)

Glk library by Andrew Plotkin, **MIT** (see LICENSE): it runs the game's windows and input as data
(JSON), which the reader draws on the e-paper screen and answers.

- Source: https://github.com/erkyrath/remglk
- Commit: 7d53a46a9d40d2e569b154e4740e8ac4eee67cb8 (2025-06-12).
- Files: every `*.c` / `*.h`, LICENSE and README.txt. **Unmodified.** `main.c` is compiled with its `main()`
  renamed to `remglk_main()` (src/games/interactive/RemglkMain.c), which the device calls with the same
  options as on a desktop.

Its stdin/stdout are the IF task's own streams (connected to the reader in memory), and its file access
goes through the standard C library to the SD card (the reader registers the card with the VFS).
