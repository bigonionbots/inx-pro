/**
 * @file GbApu.c
 * @brief Compiles the vendored MiniGB APU (Game Boy sound) from CrankBoy.
 */

#if INX_HAS_GAMES || defined(GB_HOST_TEST)

#include "GbSession.h"
// The APU renders at GBS_AUDIO_RATE (the Metalio's audio chip runs at a fixed 16 kHz).
#define FREQ_INC_REF GBS_AUDIO_RATE
#include "../../../third_party/crankboy/libs/minigb_apu/minigb_apu.c"

#endif
