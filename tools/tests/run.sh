#!/bin/sh
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
ROOT=$(CDPATH= cd -- "$HERE/../.." && pwd)
OUT="${TMPDIR:-/tmp}/tab5-live-stream-protocol-test"

c++ -std=c++17 -Wall -Wextra -Werror \
    -I"$ROOT/app" \
    "$HERE/live_stream_protocol_test.cpp" \
    "$ROOT/app/live/live_stream_protocol.cpp" \
    -o "$OUT"
"$OUT"

cc -std=c11 -Wall -Wextra -Werror -c \
    -I"$ROOT/esp-devkit/idf_compat/include" \
    "$ROOT/esp-devkit/idf_compat/src/esp_timer.c" \
    -o "${OUT}-esp_timer.o"
c++ -std=c++17 -Wall -Wextra -Werror \
    -I"$ROOT/app" \
    -I"$ROOT/esp-devkit/idf_compat/include" \
    "$HERE/live_stats_test.cpp" \
    "$ROOT/app/live/live_stats.cpp" \
    "${OUT}-esp_timer.o" \
    -o "${OUT}-live-stats"
"${OUT}-live-stats"

c++ -std=c++17 -Wall -Wextra -Werror \
    -I"$ROOT/app" \
    "$HERE/eco_night_test.cpp" \
    -o "${OUT}-eco-night"
"${OUT}-eco-night"
