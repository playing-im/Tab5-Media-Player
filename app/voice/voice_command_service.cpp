/* SPDX-License-Identifier: MIT */
#include "voice_command_service.hpp"
#ifdef ESP_PLATFORM

#include "esp_heap_caps.h"
#include "esp_log.h"
#include "esp_mn_iface.h"
#include "esp_mn_models.h"
#include "esp_mn_speech_commands.h"
#include "model_path.h"

#include <cstdlib>
#include <cstring>

namespace {
constexpr const char *kTAG = "voice_cmd";

// Phrase ids are the first column of esp_sr/commands_en.txt. Keep this table
// in lockstep with that file.
struct VoiceCommandDef {
    int id;
    const char *action;
};

const VoiceCommandDef kCommands[] = {
    {1, "chooser"},      // CHOOSE AVATAR / AVATAR
    {2, "clock"},        // CLOCK
    {3, "quote"},        // QUOTE
    {4, "music"},        // MUSIC
    {5, "roon"},         // ROON
    {6, "video"},        // VIDEO
    {7, "exit"},         // EXIT
    {8, "play"},         // PLAY
    {9, "pause"},        // PAUSE
    {10, "playpause"},   // PLAY PAUSE
    {11, "play"},        // RESUME
    {12, "next"},        // NEXT / NEXT TRACK
    {13, "previous"},    // PREVIOUS / PREVIOUS TRACK
    {14, "volumeup"},    // VOLUME UP
    {15, "volumedown"},  // VOLUME DOWN
    {16, "volumeup"},    // LOUDER
    {17, "volumedown"},  // QUIETER
    {18, "stop"},        // STOP
    {19, "local"},       // INFUSE / LOCAL (shelf Local tab)
    {20, "reading"},     // READING / STORIES / STORY / BOOKS (shelf Stories tab)
    {21, "planner"},     // PLANNER / CALENDAR (the week board)
    {22, "schedule"},    // SCHEDULE / AGENDA (the day agenda)
    {23, "events"},      // EVENTS / COMING UP (the outward week board)
    {24, "diary"},       // DIARY / JOURNAL (the weekly diary cards)
    {25, "videoday"},    // TODAY'S VIDEO / DAILY VIDEO (the day's broadcast)
    {26, "backlog"},     // BACKLOG / PROJECTS / QUEUE (project backlog screen)
};

const char *action_for_id(int id) {
    for (const auto &def : kCommands) {
        if (def.id == id) return def.action;
    }
    return nullptr;
}

srmodel_list_t *s_models = nullptr;
esp_mn_iface_t *s_mn = nullptr;
model_iface_data_t *s_mn_data = nullptr;
char s_model_name[64] = {};
int s_chunk_size = 0;
int s_sample_rate = 0;
int16_t *s_chunk = nullptr;
size_t s_chunk_fill = 0;
bool s_ready = false;
bool s_listening = false;
}  // namespace

bool voice_command_init() {
    if (s_ready) return true;
    ESP_LOGI(kTAG, "MultiNet7 init (internal free=%u psram free=%u)",
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));

    s_models = esp_srmodel_init("model");
    if (!s_models) {
        ESP_LOGE(kTAG, "no ESP-SR models (missing `model` partition?)");
        return false;
    }
    for (int i = 0; i < s_models->num; i++) {
        ESP_LOGI(kTAG, "model[%d] = %s", i,
                 s_models->model_name ? s_models->model_name[i] : "?");
    }

    char *model_name = esp_srmodel_filter(s_models, ESP_MN_PREFIX, ESP_MN_ENGLISH);
    if (!model_name) {
        ESP_LOGE(kTAG, "no English MultiNet model in `model` partition");
        return false;
    }
    std::strncpy(s_model_name, model_name, sizeof(s_model_name) - 1);
    s_model_name[sizeof(s_model_name) - 1] = '\0';

    s_mn = esp_mn_handle_from_name(s_model_name);
    if (!s_mn || !s_mn->create || !s_mn->detect) {
        ESP_LOGE(kTAG, "no MultiNet handle for '%s'", s_model_name);
        return false;
    }
    s_mn_data = s_mn->create(s_model_name, 6000);
    if (!s_mn_data) {
        ESP_LOGE(kTAG, "MultiNet create failed for '%s'", s_model_name);
        return false;
    }

    // model_create() loads multinet_model/fst/commands_en.txt into the global
    // command list; push that FST into this model instance before first
    // detect().
    esp_mn_error_t *update_err = esp_mn_commands_update();
    if (update_err && update_err->num > 0) {
        ESP_LOGW(kTAG, "command update rejected %d phrase(s)", update_err->num);
        for (int i = 0; i < update_err->num; i++) {
            const esp_mn_phrase_t *p =
                update_err->phrases ? update_err->phrases[i] : nullptr;
            if (p) ESP_LOGW(kTAG, "  rejected: %d,%s", p->command_id, p->string);
        }
    }
    const bool have_clock = esp_mn_commands_get_from_string("CLOCK") != nullptr;
    ESP_LOGI(kTAG, "commands loaded: CLOCK %s", have_clock ? "present" : "MISSING");

    s_chunk_size = s_mn->get_samp_chunksize ? s_mn->get_samp_chunksize(s_mn_data) : 0;
    s_sample_rate = s_mn->get_samp_rate ? s_mn->get_samp_rate(s_mn_data) : 0;
    if (s_chunk_size <= 0 || s_chunk_size > 4096) {
        ESP_LOGE(kTAG, "unsupported chunksize=%d", s_chunk_size);
        return false;
    }
    s_chunk = static_cast<int16_t *>(
        heap_caps_malloc(sizeof(int16_t) * (size_t)s_chunk_size,
                         MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    if (!s_chunk) {
        ESP_LOGE(kTAG, "chunk buffer alloc failed");
        return false;
    }
    s_ready = true;
    ESP_LOGI(kTAG, "ready model=%s chunksize=%d rate=%d commands=%u free=%u psram=%u",
             s_model_name, s_chunk_size, s_sample_rate,
             (unsigned)(sizeof(kCommands) / sizeof(kCommands[0])),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
             (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    return true;
}

bool voice_command_ready() { return s_ready; }

void voice_command_deinit() {
    if (!s_ready && !s_mn_data && !s_chunk && !s_models) return;
    if (s_mn && s_mn_data && s_mn->destroy) s_mn->destroy(s_mn_data);
    s_mn_data = nullptr;
    s_mn = nullptr;
    if (s_chunk) {
        free(s_chunk);
        s_chunk = nullptr;
    }
    if (s_models) {
        esp_srmodel_deinit(s_models);
        s_models = nullptr;
    }
    s_ready = false;
    s_listening = false;
    s_chunk_fill = 0;
    s_chunk_size = 0;
    s_sample_rate = 0;
}

void voice_command_begin() {
    if (!s_ready) return;
    s_chunk_fill = 0;
    s_listening = true;
    if (s_mn->clean) s_mn->clean(s_mn_data);
}

bool voice_command_feed(const int16_t *samples, size_t count,
                        const char **action_out, int *command_id_out) {
    if (!s_ready || !s_listening || !samples || count == 0) return false;

    size_t offset = 0;
    while (offset < count && s_listening) {
        const size_t need = (size_t)s_chunk_size - s_chunk_fill;
        const size_t take = (count - offset < need) ? (count - offset) : need;
        std::memcpy(s_chunk + s_chunk_fill, samples + offset, take * sizeof(int16_t));
        s_chunk_fill += take;
        offset += take;
        if (s_chunk_fill < (size_t)s_chunk_size) break;
        s_chunk_fill = 0;

        const esp_mn_state_t state = s_mn->detect(s_mn_data, s_chunk);
        if (state == ESP_MN_STATE_DETECTING) continue;
        if (state == ESP_MN_STATE_TIMEOUT) {
            s_listening = false;
            ESP_LOGI(kTAG, "timeout");
            return false;
        }
        if (state != ESP_MN_STATE_DETECTED) continue;

        s_listening = false;
        const esp_mn_results_t *result =
            s_mn->get_results ? s_mn->get_results(s_mn_data) : nullptr;
        if (!result || result->num <= 0) {
            ESP_LOGW(kTAG, "detected but empty result");
            return false;
        }
        const int command_id = result->command_id[0];
        const char *action = action_for_id(command_id);
        ESP_LOGI(kTAG, "detected id=%d phrase=%d prob=%.3f string='%s' action=%s",
                 command_id, result->phrase_id[0], result->prob[0], result->string,
                 action ? action : "(unmapped)");
        if (!action) return false;
        if (action_out) *action_out = action;
        if (command_id_out) *command_id_out = command_id;
        return true;
    }
    return false;
}

void voice_command_end() {
    if (!s_ready) return;
    s_listening = false;
    s_chunk_fill = 0;
}

int voice_command_chunk_size() { return s_chunk_size; }
int voice_command_rate() { return s_sample_rate; }
const char *voice_command_model_name() { return s_model_name[0] ? s_model_name : "-"; }

#else  // !ESP_PLATFORM

bool voice_command_init() { return false; }
bool voice_command_ready() { return false; }
void voice_command_deinit() {}
void voice_command_begin() {}
bool voice_command_feed(const int16_t *, size_t, const char **, int *) { return false; }
void voice_command_end() {}
int voice_command_chunk_size() { return 0; }
int voice_command_rate() { return 0; }
const char *voice_command_model_name() { return "-"; }

#endif  // ESP_PLATFORM
