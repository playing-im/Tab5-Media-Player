/* SPDX-License-Identifier: MIT */
#pragma once

// Onboard MIPI-CSI camera (Tab5 SC2356 / SC202CS-compatible sensor).
// Starts the 24 MHz CAM_MCLK and registers the `camera` harness command.
void camera_service_start();
