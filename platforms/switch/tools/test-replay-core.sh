#!/usr/bin/env bash
# aleks2 (replay phase 1): builds and runs replay_core_test.cpp against extern/aurora/lib/gx/replay_core.hpp (no
# dependencies), with ASan/UBSan when the compiler has them.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
out="${TMPDIR:-/tmp}/dusk-replay-core"
mkdir -p "$out"
cd "$out"
flags=(-std=c++20 -Wall -Wextra -O2 -g -I"$root/extern/aurora/lib")
if [ "${SANITIZE:-1}" = "1" ] && echo 'int main(){}' | g++ -x c++ -fsanitize=address,undefined - -o /dev/null 2>/dev/null; then
  flags+=(-fsanitize=address,undefined -fno-omit-frame-pointer)
fi
g++ "${flags[@]}" "$here/replay_core_test.cpp" -o replay_core_test
./replay_core_test
