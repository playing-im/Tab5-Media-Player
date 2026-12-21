# ESP-SR English command model (Tab5)

Tab5 runs English **MultiNet7** fixed commands after the microWakeWord
(`hygge` "哈吉哈吉" or `benben` "本本本本", selected by the shelf member).
`model/fst/commands_en.txt` is the custom phrase list (id, phrase, phonemes;
`tool/multinet_g2p.py` mapping) and is the single source of truth. Id 6
("video") carries alias phrases `TV`, `WATCH` and alternate `video`
pronunciations because MultiNet7's `VgDmb` match for "video" is unreliable. Phrase ids
map to local actions in `app/voice/voice_command_service.cpp`; run
`python3 esp_sr/check_commands.py` after editing either file.

The IDF build packages the model automatically: `sdkconfig.defaults` selects
`CONFIG_SR_MN_EN_MULTINET7_QUANT=y` (built-in `mn7_en` from the managed
esp-sr component) and points `CONFIG_ESP_SR_EXTERNAL_MODEL_PATH` at
`esp_sr/model`, whose `fst/` directory supplies our `commands_en.txt` and
overwrites the stock file in the packed `fst` model. `esp_sr/model/fst/_MODEL_INFO_`
must stay non-empty: `movemodel.py` only discovers external model folders
that contain a `_MODEL_INFO_` file. Do not commit `srmodels.bin`; the build
creates `esp32p4/build/srmodels/srmodels.bin` (2.76 MB, 3 MB model partition)
and `idf.py flash` writes it to `0xba0000`.

Flash layout (`esp32p4/partitions.csv`): factory 4.5 MB @ `0x20000`,
resources 7 MB @ `0x4a0000`, model 3 MB @ `0xba0000`.

`build_model.py` is an offline builder/inspector for a standalone packed
binary (default `/tmp/tab5-srmodels.bin`); normal builds do not need it.

Verification hooks (no speaker output): harness `voice` reports
`mic/mn/wake/state/word/wakes/last/model/chunk/rate`; `voicecmd <action>`
injects a local action directly; `voicepcm begin|add <b64>|run [listen]`
replays 16 kHz mono s16le PCM through the same wake -> command cascade.
