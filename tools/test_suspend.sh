#!/bin/bash
# PC test of thread suspension (x86-64 Linux, no phone, no qemu, no CMake).
set -e
cd "$(dirname "$0")/.."
B=build/suspend-test; mkdir -p $B
Z=third_party/zydis
INC="-Irecomp -Iruntime -I$Z/include -I$Z/src -I$Z/dependencies/zycore/include -DZYDIS_STATIC_BUILD -DZYCORE_STATIC_BUILD"
for f in $Z/src/*.c; do gcc -c -O1 $INC "$f" -o $B/$(basename "$f" .c).o; done
for f in runtime/{rt_core,rt_win,rt_crt,rt_emu,rt_shell,rt_user,rt_vulkan,rt_net,rt_dbt,rt_suspend,vulkan_names,dynamic_names}.cpp recomp/{recomp,emit_int,emit_vec}.cpp tools/suspend_test.cpp; do
  g++ -std=c++20 -c -O1 -fno-strict-aliasing -DRC_BUILD_ID='"test"' $INC "$f" -o $B/$(basename "$f" .cpp).o
done
g++ $B/*.o -o $B/suspend_test -pthread
timeout 120 $B/suspend_test
