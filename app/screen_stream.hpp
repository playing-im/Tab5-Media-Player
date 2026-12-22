/* SPDX-License-Identifier: MIT */
#pragma once

#include <cstdint>

// The panel's own screen over HTTP: GET /screen.jpg (one JPEG of what the
// panel shows) and GET /screen.mjpeg (multipart/x-mixed-replace stream of the
// same stills). Reads the shown image through the BSP harness readback
// (BSP_DISPLAY_CAP_READBACK) and JPEG-encodes it row by row with the image
// framework — the same path the test harness `snap` command uses, just over a
// socket instead of the console.
//
// A panel without readback answers 501 with the reason, never a blank image.
namespace screen_stream {

inline constexpr uint16_t kPort = 5089;

// Starts the listener task. Idempotent; call once after display_init().
void start();

}  // namespace screen_stream
