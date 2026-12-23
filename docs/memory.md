# Memory hygiene and leak testing

## Why the board once said "Station unavailable"

The message says the station is down, but the station can be perfectly
healthy: when the **internal heap** is exhausted (`heap_caps_get_free_size(
MALLOC_CAP_INTERNAL)` in the low kilobytes, largest block under 100 bytes),
the shelf health probe, planner feed and stream worker tasks all fail to
allocate their stacks/contexts and the UI reports an unreachable station.
The station process was still answering `/health` on port 5090 in that
incident.

The leak was a class of bug, not one screen. FreeRTOS' `vTaskDelete()` is an
abrupt task termination: **it does not unwind C++ and does not run local
destructors**. Worker tasks in the app ended with `vTaskDelete...()` while
local `std::string`, `std::vector`, `std::shared_ptr` and `std::weak_ptr`
objects were still in scope. Two examples:

- `HyggeShelfScreen::health_task` runs every 2 s. Its local
  `std::string response` leaked its 140-byte heap buffer on every poll
  (about 4 KB/min), and a leaked `std::weak_ptr` copy keeps a
  `shared_ptr` control block alive even after the owning screen is gone.
- `PlannerScreen::fetch_task` kept `path`, `body` (the JSON response),
  the snapshot and a `weak_ptr` alive past `vTaskDelete()`, leaking roughly
  1.4 KB of internal RAM per planner open/close. Clock, music, camera and
  the voice control task had the same pattern.

Quote and music's voice/fetch/control tasks had already been partially fixed
with a local `run` lambda; the rest were not. The fix is mechanical: **run
the task body inside a scope, then delete the task outside it** (or in an
inner block):

```cpp
void SomeScreen::fetch_task(void *arg) {
    // Run the body in a scope so local C++ destructors execute before
    // vTaskDelete() kills the task (FreeRTOS does not unwind C++).
    auto run = [](void *arg) {
        auto *context = static_cast<FetchContext *>(arg);
        std::string body;
        // ... work, lv_async_call(...) ...
    };
    run(arg);
#ifdef ESP_PLATFORM
    vTaskDeleteWithCaps(nullptr);
#else
    vTaskDelete(nullptr);
#endif
}
```

Early returns inside the lambda return from the lambda (destructors run),
never call `vTaskDelete()` directly. `new`-allocated task contexts still need
`delete context` inside the body, as before. This is the same rule the
FreeRTOS documentation states: memory allocated by task code is not freed
automatically and must be released before deletion.

## The other way into "Station unavailable"

The same message also appears when the station really is unreachable - and
that state used to be able to exhaust the heap on its own:

- The health probe connected with a blocking `connect()`. To an unreachable
  host that retries for tens of seconds, so the probe's worker task (12 KB
  SPIRAM stack, plus the socket's buffers) stayed pinned that whole time.
- The poll re-armed a new probe after 8 s even while the old one was still
  blocked (`kHealthStaleMs`), so an unreachable station accumulated blocked
  probes - each holding a stack and a socket - until the memory ran out.
  The bubble then appeared, and the heap exhaustion it caused made the next
  probe fail as well.

Both halves are fixed: the probe connects with a deadline
(`station::connect_with_timeout()` - non-blocking connect plus `select()`),
so it always finishes inside its timeout, and the shelf now treats a single
missed probe as a hiccup: the bubble appears after two consecutive failures
and disappears on the next healthy answer. The bubble text carries the
address it tried, so a host whose LAN IP changed is visible at a glance.

## Triage: the shelf says "Station unavailable"

Three different things produce the same bubble, and they need different
fixes. The device log now tells them apart - read it from the serial
console (`run.sh esp32p4 --verify ... --log`, or `idf.py monitor`):

| log line | what it means |
|---|---|
| `shelf: health probe failed: unreachable (no network yet, int_free=…)` | the Wi-Fi is not up yet (boot). Not counted, no bubble. |
| `shelf: health probe failed: refused (int_free=…)` | the host answered: nothing is listening on port 5090 → the station process is down. |
| `shelf: health probe failed: timeout (int_free=…)` | the host did not answer within 2 s → the host is busy, filtered, or the link dropped. |
| `shelf: health probe failed: unreachable (int_free=…)` | no route to the host → ARP/route problem, or the host left the LAN. |
| `shelf: health: ok again after N failed probe(s)` | recovered; the bubble clears on this line. |
| `planner: feed /planning?member=… failed: <reason> (int_free=…)` | the same reasons for the planner feed; `music state failed:` and `clock feed failed:` read the same way. |

`int_free` in those lines is the device's internal heap. If it is in the
single-digit kilobytes, the device is the problem (the leak class below); if
it is tens of kilobytes, the host or the network is.

Host-side checks, in this order:

```sh
cat .daemons/station.pid && ps -p "$(cat .daemons/station.pid)" -o pid,lstart,command=
curl -s 127.0.0.1:5090/health          # {"ok": true, ...}
tail -20 .daemons/station_healthcheck.log   # probe-fail / alarm / condition-cleared
```

`station_healthcheck.log` is the history of the station being down: an
`alarm` line means the supervisor restarted it, and `condition-cleared`
means it came back.

The bubble needs **two consecutive** failed probes, and a probe that failed
while the Wi-Fi was still associating is not counted at all - so a single
hiccup, or the seconds right after a boot, never show it.

### If a test stops the station

The station is supervised by `scripts/station_healthcheck.py` (pid in
`.daemons/station_healthcheck.pid`). When the station process dies and its
pid file is still there, the supervisor restarts it through
`scripts/station.sh start` with the same arguments it inherited - so killing
the station process is recoverable. Do not kill the supervisor, and do not
use `station.sh stop` (that removes the pid file, which reads as a
deliberate stop and suppresses the restart).

After a test that stopped it, restore and verify:

```sh
cat .daemons/station.pid
ps -p "$(cat .daemons/station.pid)" -o command=   # same args as before
curl -s 127.0.0.1:5090/health
```

## Test strategy

The layers below catch different failure modes; use all four.

### 1. Prevention — review every `vTaskDelete`

Any function that calls `vTaskDelete()` / `vTaskDeleteWithCaps()` must have
no local object with a non-trivial destructor alive at the call. Prefer the
`run(arg)` lambda pattern above, including in bench tasks. A quick search to
audit a new change:

```sh
grep -rn "vTaskDelete" app --include="*.cpp"
```

Also watch for:

- a local `std::weak_ptr` copy: its destructor releases a weak reference; if
  skipped, the control block leaks forever even after the strong owners are
  gone;
- `lv_async_call` closures and LVGL event closures: they are `new`ed and freed
  by the LVGL thread when they run / on `LV_EVENT_DELETE` — keep the captured
  state consistent with that lifetime.

### 2. Fast device soak test — `tools/memleak_check.py`

This is the regression gate. It drives the real UI through the harness and
asserts heap drift stays bounded.

```sh
# build + flash first (run.sh esp32p4 build / flash), then:
nix develop -c python3 tools/memleak_check.py \
  --port /dev/cu.usbmodem1301 --reset --scenario all --cycles 3
```

- `--scenario idle` waits 12 s with no input. This alone catches polling
  leaks such as the old 140 B per `/health` probe.
- `--scenario screens` cycles quote, clock, avatar chooser, music and planner
  open → dwell → exit; this exercises the screen destructors, `lv_async_call`
  retirement and the fetch tasks.
- `--scenario roon` switches to Benben and repeats Roon open → dwell → exit,
  covering its state/cover tasks and strict external-zone screen without
  sending transport controls, then restores Hygge. It is included in `all`.
- `--scenario planner` opens the planner and performs week swipes and detail
  taps, so the HTTP feed / async snapshot path runs repeatedly too.
- The script warms caches for one pass, then samples memory after each cycle.
  Sampling takes the **maximum free reading over a short window** because the
  shelf health poll runs a 12 KB SPIRAM-stack task every 2 s; catching that
  task in flight would look like a temporary dip. A real leak lowers every
  sample. It checks internal and PSRAM slopes (bytes/cycle), total drop, and
  the minimum largest internal free block.
- Defaults: slope ≤ 96 B/cycle, total drop ≤ 512 B, PSRAM slope ≤ 4 KB/cycle,
  internal largest free block ≥ 32 KB, idle drop ≤ 512 B. These tolerate
  allocator noise while failing the old bugs by a wide margin (planner was
  ~1.4 KB/cycle; the `/health` poll lost ~70 B/s, so ~840 B over a 12 s idle
  window).
- For a longer soak use `--cycles 30` (each screen pass takes ~15 s plus
  dwell times). The test resets nothing on its own; `--reset` reboots the
  board first and waits for the shelf to settle.

The `mem` harness command (`app/mem_harness.cpp`) is what the test reads:

```
mem -> OK mem int_free=... int_largest=... int_min=... psram_free=... psram_largest=...
```

`voicecmd` also logs the same figures for manual spot checks.

### 3. Localising a leak — ESP-IDF heap tracing

When the soak fails, build a diagnostic image (do not commit the sdkconfig
changes; `esp32p4/sdkconfig` is gitignored):

```
CONFIG_HEAP_TRACING_STANDALONE=y
CONFIG_HEAP_TRACING_STACK_DEPTH=3      # raise for deeper stacks
CONFIG_ESP_SYSTEM_USE_FRAME_POINTER=y  # required for RISC-V backtraces
```

Then the harness gains `heaptrace` (`app/heap_trace_harness.cpp`; compiled
out when tracing is off):

```
wait 1000
heaptrace start
voicecmd planner
wait 2000
voicecmd exit
wait 1500
heaptrace stop internal          # also psram | all
```

The record buffer is 6000 records in PSRAM. Check the summary for
`overflow=0` — a saturated trace silently drops allocations and proves
nothing. Each dumped line is `size bytes (@ addr, Internal|PSRAM) ...
caller a:b:c`. Symbolise the addresses with the built ELF:

```sh
nix develop -c riscv32-esp-elf-addr2line -e esp32p4/build/tab5-media-player.elf \
  -f -C 0x402d24d2 0x4013b9e8 ...
```

Notes from the field:

- On RISC-V, `CONFIG_ESP_SYSTEM_USE_FRAME_POINTER` is required for
  `CONFIG_HEAP_TRACING_STACK_DEPTH > 0`; otherwise the caller list is empty.
- The trace points at `operator new` are often as deep as the capture goes:
  libstdc++'s `operator new` is prebuilt without frame pointers, so stack
  walking stops there. If a leak is in C++ objects, temporarily override
  global `operator new`/`operator delete` in a debug build and record
  `__builtin_return_address`/`esp_fp_get_callers` per pointer; that is how
  the leaked `std::weak_ptr`/`std::string` task locals above were pinned to
  `health_task` and `fetch_task`.
- Also pause and compare: tracing an idle window gives a baseline of normal
  background allocations (e.g. `PackedFont::cached` glyphs and LVGL caches
  warm up once and then stop growing). Subtract that before blaming a
  screen.
- `heap_trace_dump_caps(MALLOC_CAP_INTERNAL)` / `(MALLOC_CAP_SPIRAM)` split
  the dump; internal RAM is the one that runs out first on this board.
- After investigating, remove the tracing/frame-pointer config and rebuild.

Reference: ESP-IDF [Heap Memory Debugging][idf-heap] and
[heap tracing example][idf-tracing]; [ESP-Techpedia memory debugging][esp-techpedia]
lists `heap_caps_get_per_task_info()` and task-stack inspection alongside heap
tracing.

### 4. Host-side dynamic checks and LVGL unit-style tests

- The simulator (`./run.sh simulator --verify simulator/verify/planner.txt`)
  shares the same C++ code, so logic bugs show up without flashing. On macOS
  you can attach `leaks <pid>` to a running simulator while cycling screens;
  it is a coarse "still allocated at exit" check and will list intentional
  static caches, so use it for comparison between revisions rather than as a
  pass/fail gate.
- For code that runs on the host, AddressSanitizer/LeakSanitizer
  (`-fsanitize=address,undefined` with `ASAN_OPTIONS=detect_leaks=1`) is the
  fast choice; Valgrind Memcheck is the fallback when you cannot rebuild.
- LVGL's own UI-test guidance for allocator monitoring is a useful pattern
  for self-contained widget tests: record free memory, create/delete the
  object in a loop, and allow a small tolerance (~32 bytes) for
  fragmentation. This firmware replaces LVGL's allocator with
  `esp-devkit/libs/lvgl/lv_mem_spiram.c` (PSRAM-first `heap_caps`), so use
  `heap_caps_get_free_size` / `mem` on the device rather than
  `lv_mem_monitor()` (its core is a no-op here).
- The existing verify scripts (`simulator/verify/*.txt`) remain the
  functional UI checks; run the relevant ones plus `memleak_check.py` before
  a firmware delivery.

### 5. Production/field visibility

`voicecmd` logging already reports `int_free`, `int_largest`, `psram_free`
and `psram_largest` on each action, and `mem` is available in harness builds.
When a device reports "Station unavailable", check `int_free` first: a healthy
station with a very small largest internal block is this leak class, not a
network outage.

## References

- [ESP-IDF Heap Memory Debugging][idf-heap]
- [ESP-Techpedia: Locating Memory Issues][esp-techpedia]
- [FreeRTOS vTaskDelete docs][freertos-delete] and the
  [FreeRTOS forum thread on C++ RAII in tasks][freertos-raii]
- [LVGL UI Testing — Memory Usage][lvgl-test] (loop-and-tolerance pattern)
- [Keyence: memory leak detection methods][keyence] (heap trend, watermarks,
  error-path aging)
- [Saltmere: ESP32 heap tracing and fragmentation][saltmere] (buffer-overflow
  caveat in standalone tracing)

[idf-heap]: https://docs.espressif.com/projects/esp-idf/en/stable/esp32/api-reference/system/heap_debug.html
[idf-tracing]: https://github.com/espressif/esp-idf/tree/master/examples/system/heap_task_tracking
[esp-techpedia]: https://docs.espressif.com/projects/esp-techpedia/en/latest/esp-friends/advanced-development/debugging/heap-stack-debugging.html
[freertos-delete]: https://docs.freertos.org/Documentation/02-Kernel/04-API-references/01-Task-creation/03-vTaskDelete
[freertos-raii]: https://forums.freertos.org/t/c-raii-in-freertos/6909
[lvgl-test]: https://lvgl.io/docs/open/debugging/test
[keyence]: https://www.keyence.co.jp/ss/general/embedded-software/debug-development-environment/memory-leak-detection.jsp
[saltmere]: https://w0rxbend.github.io/saltmere/articles/iot-embedded/2026-08-27-esp32-heap-tracing-fragmentation/
