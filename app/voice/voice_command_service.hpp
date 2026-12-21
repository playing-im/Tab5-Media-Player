/* SPDX-License-Identifier: MIT */
#pragma once
#include <cstddef>
#include <cstdint>

// ESP-SR MultiNet7 English fixed-command service. Feed 16 kHz mono s16 frames
// after voice_command_begin(); true is returned once a command matched, with
// the local action string ("clock", "quote", "playpause", ...).
bool voice_command_init();
bool voice_command_ready();
void voice_command_deinit();
void voice_command_begin();
bool voice_command_feed(const int16_t *samples, size_t count,
                        const char **action_out, int *command_id_out);
void voice_command_end();
int voice_command_chunk_size();
int voice_command_rate();
const char *voice_command_model_name();
