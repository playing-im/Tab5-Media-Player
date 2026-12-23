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

c++ -std=c++17 -Wall -Wextra -Werror \
    -I"$ROOT/app" \
    "$HERE/eco_night_test.cpp" \
    -o "${OUT}-eco-night"
"${OUT}-eco-night"
