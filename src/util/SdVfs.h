/**
 * @file SdVfs.h
 * @brief The SD card in the C library's file layer (fopen() etc.), at /sd, served by SdFat.
 */
#pragma once

#if INX_HAS_IF

/**
 * The firmware reads the card with SdFat directly, which the C library's fopen() does not reach.
 * Vendored code that opens files the standard way (the interactive-fiction engines: story files,
 * saves) gets the card under /sd through this: "/sd/games/if/advent.z5" is "/games/if/advent.z5"
 * on the card. Every call takes the SD lock (SdIoMutex), so any task may use it.
 */
namespace SdVfs {

constexpr const char* MOUNT = "/sd";

/** Registers /sd (once; later calls do nothing). False if the VFS would not take it. */
bool mount();

}  // namespace SdVfs

#endif  // INX_HAS_IF
