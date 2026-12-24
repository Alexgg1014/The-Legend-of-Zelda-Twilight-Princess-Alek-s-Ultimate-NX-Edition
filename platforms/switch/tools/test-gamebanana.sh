#!/usr/bin/env bash
# aleks2 (gamebanana-mods): host test for the GameBanana installer (src/dusk/gamebanana/gb_core.cpp, gb_archive.cpp).
# Needs miniz and nlohmann/json: MINIZ_DIR and JSON_INCLUDE, by default from a build's _deps (or DEPS); and liblzma:
# LZMA_INCLUDE and LZMA_LIB when it is not installed for the compiler.
# "--real <mod id> <folder>" installs a real mod over the network with curl; "--sweep <files>" unpacks real archives.
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
deps="${DEPS:-$(ls -d "$root"/build/*/_deps 2>/dev/null | head -1)}"
miniz="${MINIZ_DIR:-$deps/miniz-src}"
json="${JSON_INCLUDE:-$deps/nlohmann_json-src/single_include}"
la="$root/platforms/switch/third_party/libarchive"
out="${TMPDIR:-/tmp}/dusk-gamebanana-test"
mkdir -p "$out/la"
cd "$out"
san=()
if [ "${SANITIZE:-1}" = "1" ] && echo 'int main(){}' | g++ -x c++ -fsanitize=address,undefined - -o /dev/null 2>/dev/null; then
  san=(-fsanitize=address,undefined -fno-omit-frame-pointer)
fi
lzma=(${LZMA_INCLUDE:+-idirafter "$LZMA_INCLUDE"})
flags=(-std=c++20 -Wall -Wextra -O1 -g -I"$root/src" -I"$miniz" -I"$json" -I"$la/src" "${lzma[@]}" "${san[@]}")
cflags=(-std=gnu11 -O1 -g -ffunction-sections -DHAVE_CONFIG_H -I"$la" -I"$la/src" "${lzma[@]}" -include la_guard.h "${san[@]}")
printf '%s\0' "$la"/src/*.c | xargs -0 -P 8 -I{} sh -c 'f="$1"; shift; gcc "$@" -c "$f" -o "la/$(basename "$f" .c).o"' _ {} "${cflags[@]}"
gcc -O1 -g -c "$miniz/miniz.c" -I"$miniz" -o miniz.o "${san[@]}" &
g++ "${flags[@]}" -c "$la/la_guard.cpp" -o la_guard.o &
g++ "${flags[@]}" -c "$root/src/dusk/gamebanana/gb_core.cpp" -o gb_core.o &
g++ "${flags[@]}" -c "$root/src/dusk/gamebanana/gb_archive.cpp" -o gb_archive.o &
g++ "${flags[@]}" -c "$root/src/dusk/hd_pack/hd_pack_core.cpp" -o hd_pack_core.o &
g++ "${flags[@]}" -c "$here/gamebanana_test.cpp" -o gamebanana_test.o
for job in $(jobs -p); do wait "$job"; done
g++ "${flags[@]}" -Wl,--gc-sections gamebanana_test.o gb_core.o gb_archive.o hd_pack_core.o miniz.o la_guard.o la/*.o "${LZMA_LIB:--llzma}" -o gamebanana_test
ARCHIVES="$here/testdata/archives" LC_ALL=C ./gamebanana_test "$@"
