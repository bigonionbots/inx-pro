// Compiles the vendored RemGlk source third_party/remglk/rgevent.c (MIT) when interactive fiction is on.
#if INX_HAS_IF
// The compatibility header must come before the vendored source.
// clang-format off
#include "RemglkCompat.h"
#include "../../../../third_party/remglk/rgevent.c"
// clang-format on
#endif
