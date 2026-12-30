/*
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 Hiroki Kawakami
 */

#pragma once
#include <cstddef>
#include <cstdint>
#include <string>

#include "render_target.hpp"
#include "media_player.hpp"
#include "media/media_types.hpp"

bool video_presenter_begin(const SharedSram &sram, bsp_rotation_t rotation);
void video_presenter_end();

/* MJPEG normally decodes in the presenter task. pipeline_mjpeg opts into the
 * decode/ready queues used by the interframe codecs, including due_us scheduling. */
bool video_presenter_open_stream(const TrackInfo &track, std::string *error,
                                 bool pipeline_mjpeg = false);

bool video_presenter_pipelined();
bool video_presenter_needs_source();
bool video_presenter_submit(const uint8_t *data, std::size_t len,
                            VideoPresenterRelease release, void *ctx, bool present,
                            int64_t due_us, uint64_t pts_us = UINT64_MAX);

/* Optional observer invoked on the presenter worker task right after a frame
 * has been drawn and presented via show_frame (never for repaints or frames
 * dropped before draw, and never for submits that leave pts_us at the default
 * UINT64_MAX sentinel). late_us is present-completion time minus due_us.
 * Thread-safe to register/unregister with atomics; LiveStreamScreen clears it
 * in onExit so live_stats can count frames actually presented rather than
 * frames merely queued into the presenter. */
using VideoPresenterPresentCb = void (*)(uint64_t pts_us, int64_t late_us, void *user);
void video_presenter_set_present_cb(VideoPresenterPresentCb cb, void *user);
void video_presenter_flush();
void video_presenter_drain();

struct VideoInsets {
    int top = 0;
    int bottom = 0;
    int left = 0;
    int right = 0;
};

void video_presenter_set_ui_insets(const VideoInsets &insets);
void video_presenter_set_rotation(bsp_rotation_t rotation);
void video_presenter_set_source_rotation(bsp_rotation_t rotation);
/* Fills the area on both axes instead of keeping the aspect ratio; begin()
 * turns it off. */
void video_presenter_set_stretch(bool stretch);

float video_presenter_fps();
uint32_t video_presenter_late_dropped();
std::string video_presenter_error();
