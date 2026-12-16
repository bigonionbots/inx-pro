// RemGlk's main.c (MIT), its main() renamed: the IF task calls remglk_main() with desktop-style options.
#if INX_HAS_IF
// The compatibility header must come before the vendored source.
// clang-format off
#include "RemglkCompat.h"
#define main remglk_main
#include "../../../../third_party/remglk/main.c"
#undef main
// clang-format on
#endif
