/* SPDX-License-Identifier: MIT */
#pragma once

// Local action routing for Tab5 voice commands (and the simulator/harness
// injection command `voicecmd <action>`). Actions are strings produced by the
// ESP-SR command table, e.g. "clock", "quote", "music", "roon", "video",
// "exit", "playpause", "next", "volumeup", "chooser".
//
// UI actions are marshalled onto the LVGL thread; music transport actions
// post to the station `/music/control` from a short-lived worker task so the
// LVGL thread is never blocked on the network.

bool voice_actions_invoke(const char *action);
void voice_actions_register_harness();
