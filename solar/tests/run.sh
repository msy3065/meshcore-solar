#!/bin/sh
# Host tests for the solar-fixes code. Memory limit + timeout per CLAUDE.md.
#  1. LowBattSleep.h (runtime check), built for both boards
#  2. the Heltec boot check / brownout block, cut unchanged out of HeltecV4Board.cpp
set -e
cd "$(dirname "$0")"
SRC=../..
mkdir -p build
CXX="g++ -std=c++17 -Wall -Wextra -Werror -fsanitize=undefined -fno-sanitize-recover"
for plat in NRF52 ESP32; do
  def=""; [ $plat = NRF52 ] && def="-DNRF52_PLATFORM"
  $CXX $def -Istubs -o build/test_lowbatt_$plat test_lowbatt.cpp
  ( ulimit -v 4194304 2>/dev/null || true; timeout 60 ./build/test_lowbatt_$plat )
done
# the low-battery block is the last '#ifdef LOW_BATT_SLEEP' in the file (the first is the CLI hook)
H=$SRC/variants/heltec_v4/HeltecV4Board.cpp
L=$(grep -n '^#ifdef LOW_BATT_SLEEP' $H | tail -1 | cut -d: -f1)
tail -n +"$L" $H > build/heltec_block.inc
[ -s build/heltec_block.inc ] || { echo "LOW_BATT_SLEEP block not found in HeltecV4Board.cpp"; exit 1; }
$CXX -Wno-unused-function -Istubs -o build/test_heltec_boot test_heltec_boot.cpp
( ulimit -v 4194304 2>/dev/null || true; timeout 60 ./build/test_heltec_boot )
