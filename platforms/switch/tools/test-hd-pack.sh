#!/usr/bin/env bash
# aleks2 (hd-pack-lab): host test for the Dusklight HD installer (src/dusk/hd_pack/hd_pack_core.cpp).
# Needs miniz and nlohmann/json: MINIZ_DIR (miniz.c + miniz.h) and JSON_INCLUDE, by default from a build's _deps.
# Extra arguments go to the test (--real [folder] reads the real pack over the network with curl).
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
deps="${DEPS:-$(ls -d "$root"/build/*/_deps 2>/dev/null | head -1)}"
miniz="${MINIZ_DIR:-$deps/miniz-src}"
json="${JSON_INCLUDE:-$deps/nlohmann_json-src/single_include}"
out="${TMPDIR:-/tmp}/dusk-hd-pack-test"
mkdir -p "$out"
cd "$out"
flags=(-std=c++20 -Wall -Wextra -O1 -g -I"$root/src" -I"$miniz" -I"$json")
if [ "${SANITIZE:-1}" = "1" ] && echo 'int main(){}' | g++ -x c++ -fsanitize=address,undefined - -o /dev/null 2>/dev/null; then
  flags+=(-fsanitize=address,undefined -fno-omit-frame-pointer)
fi
gcc -O1 -g -c "$miniz/miniz.c" -I"$miniz" -o miniz.o $( [ "${SANITIZE:-1}" = "1" ] && echo -fsanitize=address,undefined )
g++ "${flags[@]}" "$here/hd_pack_test.cpp" "$root/src/dusk/hd_pack/hd_pack_core.cpp" miniz.o -o hd_pack_test
./hd_pack_test "$@"
