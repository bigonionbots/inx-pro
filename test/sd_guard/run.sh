#!/usr/bin/env bash
set -eu
cd "$(dirname "$0")"
binary=$(mktemp)
trap 'rm -f "$binary"' EXIT
c++ -std=c++17 -pthread -Wall -Wextra -Werror -I. -I../../src/util \
  -DARDUINO_ARCH_ESP32 -DFREEINK_DEVICE_METALIO_EINK4_PLUS=1 \
  main.cpp ../../src/util/SdIoMutex.cpp -o "$binary"
timeout 10 "$binary"
