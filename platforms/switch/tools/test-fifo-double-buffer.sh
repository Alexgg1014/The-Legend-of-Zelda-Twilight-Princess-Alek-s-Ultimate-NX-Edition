#!/usr/bin/env bash
# aleks2 (720p60 steps 1-2): builds and runs fifo_double_buffer_test.cpp against Aurora's real FIFO (extern/aurora/lib/gx/
# fifo.cpp) with the g++ on PATH, under ThreadSanitizer when the compiler has it (SANITIZE=0 turns it off).
# fmt comes from a configured build's _deps (FMT_INCLUDE=<dir> to choose); Tracy's macros are stubbed (no profiling).
set -euo pipefail
here="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
root="$(cd "$here/../../.." && pwd)"
out="${TMPDIR:-/tmp}/dusk-fifo-double-buffer"
mkdir -p "$out/stub/tracy"
cd "$out"
fmt_inc="${FMT_INCLUDE:-}"
if [ -z "$fmt_inc" ]; then
  for d in "$root"/build/*/_deps/fmt-src/include; do
    [ -f "$d/fmt/format.h" ] && fmt_inc="$d" && break
  done
fi
if [ -z "$fmt_inc" ] || [ ! -f "$fmt_inc/fmt/format.h" ]; then
  echo "no fmt headers: configure a build first or set FMT_INCLUDE" >&2
  exit 1
fi
cat > stub/tracy/Tracy.hpp <<'EOF'
#pragma once
#define ZoneScoped
#define ZoneScopedN(name)
#define TracyPlot(name, value)
#define FrameMark
EOF
flags=(-std=c++20 -O1 -g -pthread -DFMT_HEADER_ONLY -DTARGET_PC
       -I"$out/stub" -I"$fmt_inc" -I"$root/extern/aurora/include" -I"$root/extern/aurora/lib")
if [ "${SANITIZE:-1}" = "1" ] && echo 'int main(){}' | g++ -x c++ -fsanitize=thread - -o /dev/null 2>/dev/null; then
  flags+=(-fsanitize=thread)
fi
# Pre-existing upstream race, not part of the double buffer: write_data's inline fast path (fifo.hpp) grows
# detail::sBufferSize without the lock while process_to's bounds assert reads it under the lock. Only that assert
# reads it there (the processed range comes from the published target), so it is suppressed by name alone: a race
# on anything else (sRetired, sStreamBase, the buffers) still fails the test.
echo 'race:aurora::gx::fifo::detail::sBufferSize' > tsan.supp
g++ "${flags[@]}" "$root/extern/aurora/lib/gx/fifo.cpp" "$here/fifo_double_buffer_test.cpp" -o fifo_double_buffer_test
TSAN_OPTIONS="suppressions=$out/tsan.supp ${TSAN_OPTIONS:-}" ./fifo_double_buffer_test
