#!/usr/bin/env bash
# aleks2 (1.2.2): the self-contained pieces of the game-thread work, each against what it replaced: the interpolation's
# matrix table, the row-at-a-time matrix code, the display lists passed by address and the small-block cache. With
# ASan/UBSan when the compiler has them (the block cache with UBSan only: it needs the real malloc).
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
out="${TMPDIR:-/tmp}/dusk-mainthread"
mkdir -p "$out"
cd "$out"
flags=(-std=c++20 -Wall -Wextra -O2 -g -DTARGET_PC -I"$root/src" -I"$root/include" -I"$root/extern/aurora/lib"
       -I"$root/extern/aurora/lib/dolphin/mtx" -I"$root/extern/aurora/include")
asan=() ubsan=()
if [ "${SANITIZE:-1}" = "1" ] && echo 'int main(){}' | g++ -x c++ -fsanitize=address,undefined - -o /dev/null 2>/dev/null; then
  asan=(-fsanitize=address,undefined -fno-omit-frame-pointer)
  ubsan=(-fsanitize=undefined)
fi
for t in mtx_table_test mtx_simd_test dl_refs_test; do
  g++ "${flags[@]}" "${asan[@]}" "$here/$t.cpp" -o "$t"
  "./$t"
done
g++ "${flags[@]}" "${ubsan[@]}" "$here/small_block_cache_test.cpp" -o small_block_cache_test
./small_block_cache_test
echo "test-mainthread: ok"
