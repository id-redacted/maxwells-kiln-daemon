# CLAUDE.md: maxwells-kiln-daemon

ESP32 kiln controller firmware. It is a fork of [Saur0o0n/PIDKiln](https://github.com/Saur0o0n/PIDKiln) (Arduino, GPL-2.0).
It drives an old manual electric kiln: a Gare 1818, 240 V, about 28 A (confirm on the rating plate). The kiln's Kiln Sitter is broken.
Firing targets: bisque cone 04, glaze cone 5 (stoneware).

## Safety rules (non-negotiable)
- Every fault path must leave BOTH contactor outputs (SSR1 = control, EMR = safety/run-enable) OFF, latched until a human resets it.
  Never auto-resume a firing after a reset or brownout.
- Never weaken, bypass or make optional an existing safety check without asking the owner first.
- Firmware is not the last line of defense. Don't design anything that assumes it is. The hardware watchdog and the
  independent high-limit controller must work with the ESP32 dead, hung or in reset.
- Bench-test only with LEDs or a lamp load, never the kiln. Every safety feature ships with a written bench test
  procedure (see "Bench testing" below).

## Repo and workflow
- `origin` = github.com/id-redacted/maxwells-kiln-daemon (the owner's fork). `upstream` = Saur0o0n/PIDKiln.
- **Open PRs against `origin/master` only, never upstream.** Small focused commits on feature branches, one PR per safety feature.
- Base: upstream `072fe1b`. `safety-fixes` adds the first safety commit (6e48f22) on top of it.
- The owner prefers direct, concise communication.

## Code layout
Arduino sketch. All `.ino` files are concatenated by the Arduino builder (PIDKiln.ino first, then the others alphabetically), and prototypes are auto-generated.
- `PIDKiln.h`: pins, globals, enums (program states, error codes, prefs), control task and watchdog defines.
- `PIDKiln.ino`: `setup()`, watchdog config, reset-reason logging, 1 Hz timer interrupt and semaphore.
- `PIDKiln_program.ino`: program load, `START/END/ABORT/PAUSE_Program`, `SAFETY_Check`, `Thermal_Runaway_Check`,
  `Program_Loop` (control task: temperature read, PID, time-proportioned relay window).
- `PIDKiln_addons.ino`: relay/EMR/alarm outputs, `Setup_Outputs_Safe`, MAX31856 register-level driver (MAX31855 kept behind `#ifndef TC_CHIP_MAX31856`) with error-grace logic, CT current reader (`Power_Loop`, the only CT reader) and energy logging.
- `PIDKiln_http.ino`: ESPAsyncWebServer handlers and template processor (placeholder char `~`).
- `PIDKiln_LCD.ino` / `PIDKiln_input.ino`: ST7920 128x64 LCD (U8g2, HW SPI on VSPI) and rotary encoder.
- `PIDKiln_prefs.ino`: preference defaults, which `data/etc/pidkiln.conf` on SPIFFS overrides.
- `PIDKiln_logs.ino`: firing logs on SPIFFS and log rotation.
- `data/`: SPIFFS image (web UI, `etc/pidkiln.conf`, `programs/`).
- `OTA_Install/`: **upstream prebuilt binaries**. These are not built from this fork, so don't flash them.

Program states: `PR_NONE, PR_READY, PR_RUNNING, PR_PAUSED, PR_THRESHOLD, PR_ABORTED, PR_ENDED`.
**Active (heater may be on) = RUNNING, PAUSED, THRESHOLD.** Any check of "is a program active" must include all three.
**Output ownership:** `Program_Loop` owns the outputs. While active, it closes EMR and runs the relay window. On every idle iteration it calls
`Force_Outputs_Off()`, which writes both pins LOW unconditionally, so an End/Abort race can leave an output ON for at most 10 ms.
`START_Program` publishes `PR_RUNNING` last. `ABORT_Program` latches the alarm and opens both contactors before it changes any state.
The in-memory program can't be replaced while active (`load_allowed()`): web load, LCD load and Quick Program all refuse. LCD Restart is refused while active.

## Build
- PlatformIO, fully pinned in `platformio.ini`: pioarduino platform 55.03.313 = Arduino-ESP32 core 3.3.13 (IDF 5.5.6),
  board `esp-wrover-kit`, `default.csv` partitions (OTA, 1.25 MB app), SPIFFS. Libraries: ESP32Async AsyncTCP 3.6.1 and
  ESPAsyncWebServer 3.12.1, PID 1.2.1, U8g2 2.36.18, Syslog 2.0.0, Saur0o0n/MAX31855 @ acba885 (legacy build only; the MAX31856 needs no library). (EmonLib was dropped; the CT is read directly.)
- `pio run` builds the firmware and `pio run -t buildfs` builds the SPIFFS image. CI (`.github/workflows/build.yml`) runs both on every push, using PlatformIO 6.2.0.
- `src_dir = .` keeps the sketch in the root for Arduino IDE compatibility. `build_src_filter` only takes the merged `*.ino.cpp`.
- Global flags: `TEMPLATE_PLACEHOLDER=126` ('~', since a quoted char doesn't survive PIO's escaping) and `CONFIG_ASYNC_TCP_RUNNING_CORE=0`.
  The `static_assert` in PIDKiln_http.ino catches a library built without the placeholder flag. Never re-add a sketch-level `#define`, because that hides the mistake.
- **App flash is 92% full** (about 1.21 of 1.25 MB). MQTT and similar work will need a bigger app partition, which means rethinking OTA and the SPIFFS split.
- A known, benign warning: an IRAM section-attribute conflict on `onTimer`, caused by the auto-generated prototype. The function is still in IRAM.

## Tests
- `pio test -e native` runs host unit tests (Unity 2.6.1, `-Werror`) for the plain C++ core in `src/kiln/`, which has no Arduino, FreeRTOS or I/O.
  CI runs them before the firmware build. It also builds `env:wrover_variants` (`-DTC_LEGACY_MAX31855 -DNO_CT -DNO_HOUSING_TC`) so the optional-hardware `#ifdef` paths keep compiling.
- `src/kiln/kiln_types.h` holds the program state and error enums and `program_is_active()`. **Use `program_is_active()` for every
  "heater may be on" check.**
- `src/kiln/kiln_safety.{h,cpp}` holds `RunawayDetector`, `check_limits`, the thermocouple grace counter, `RelayWindow` / `relay_on_time`, `CurrentCheck`, `decode_max31856` and `parse_program_line`.
  The .ino files read globals, prefs and `millis()`, call these functions, then log, abort and switch outputs based on the result.
- **New safety logic goes into `src/kiln/` with tests first.** Keep hardware, globals and logging out of it.
- The tests are characterisation tests: they pin current behaviour. "KNOWN BUG" tests document behaviour that a follow-up will fix.
  When fixing one, change the expectation in the same commit as the code.
- Covered: which command may run in which state (`command_allowed`), step-end and ramp-clamp helpers, the step sequencer
  (`StepSequencer` in `src/kiln/kiln_program`, which `Program_calculate_steps` calls) and prefs/date parsing.
  Not covered: the bodies of START/END/ABORT (globals, SPIFFS). On-target tests (pin states through reset, the TWDT firing) need a bench board.
- **Firing simulation** (`test/test_native_firing`, part of `pio test -e native`): whole programs run against a rough two-node
  thermal model of the kiln (`kiln_model.h`), through the firmware's own `StepSequencer`, `filter_kiln_temp`, the real PID library
  (br3ttb/PID, via `test/shim/WProgram.h`), `RelayWindow`, `RunawayDetector` and `check_limits` (`firing_sim.h`).
  - Scenarios: bisque 04 and glaze 5 reach target; total element failure, thermocouple out of the kiln and MAX_Temperature abort;
    weak elements and half power end with the underfire alarm (error 18), 95% power and a controlled-cooling tail don't;
    contactor closes at most once per window.
  - `firing_sim.h` mirrors `Program_Loop`/`START_Program`/`SAFETY_Check` by hand. **Change it when you change that control path.**
  - The model is a guess, not fitted to the Gare 1818. Fit `KilnModelParams` to the first real firing log before trusting absolute numbers.
  - `SIM_CSV_DIR=/some/dir pio test -e native -f test_native_firing` writes a per-minute trace of each scenario.

## Hardware design (target)
- ESP32-WROVER. Pins: SSR1 (control) GPIO19, EMR (safety) GPIO21, ALARM GPIO26, HEARTBEAT GPIO25; HSPI MOSI13/MISO12/CLK14;
  thermocouple CS 27 (A, kiln) / 15 (B, housing); encoder 34/35/32.
- Thermocouple: 8-gauge ceramic-sheathed type K or N, on MAX31856 boards (both A and B). Type is compile-time: `TC_A_TYPE` / `TC_B_TYPE` in PIDKiln.h.
- Power: two 2-pole 40 A definite-purpose contactors with 24 VAC coils (40 VA HVAC transformer). Small SSRs or opto relays from the ESP32 drive the coils.
  - Control contactor = `SSR1` output. It is time-proportioned with a **long window (20–30 s)**, because contactors wear out at the 5 s default.
  - Safety contactor = `EMR` output, a run enable: it closes at program start and opens at end or abort.
- Hardware safety layer, independent of firmware, in series with the safety contactor coil:
  1. External hardware watchdog (retriggerable monostable or charge pump) fed by a heartbeat GPIO toggled from `Program_Loop`.
     If the heartbeat stops, the safety contactor drops.
  2. Independent high-limit controller with its own second thermocouple (a cheap standalone PID used only as an alarm/cutout).
- CT clamp (SCT-013 style) on one leg, read by the ESP32 (`ENERGY_MON_PIN`): welded-contact and element-failure detection, energy logging.
- Pull-down resistors on every relay-driver input (they cover the reset/boot window before `setup()` runs).
- Controller lives in a wall-mounted box; the kiln plugs into the box, away from kiln heat.
- **GPIO12 (HSPI MISO) is a strapping pin** (flash voltage). If it is high at boot, the module can fail to boot. The thermocouple board must not
  pull it high at reset; preferably burn the flash-voltage eFuse to 3.3 V (`espefuse.py set_flash_voltage 3.3V`, irreversible), which removes the strap.
  GPIO15 (CS B) is also a strap (boot log); its CS pull-up is harmless.

## Done on `safety-fixes` (commit 6e48f22). Verify, don't redo.
1. `Program_Loop` pinned to core 1, priority 12 (`CONTROL_TASK_CORE/PRIORITY` in PIDKiln.h).
2. Task watchdog: only `Program_Loop` subscribed (`CONTROL_WDT_TIMEOUT_MS` 10 s, panic + reset); idle tasks
   unsubscribed. Abnormal reset reasons are logged at boot, and there is no auto-resume.
3. `Setup_Outputs_Safe()` drives relay/alarm pins LOW first in `setup()` (pinMode before digitalWrite).
4. `ABORT_Program()`, web "End" and PID re-tune include `PR_THRESHOLD`.
5. `Thermal_Runaway_Check()`: aborts with `PR_ERR_THERMAL_RUNAWAY` if set ≥ kiln + 5 °C and the kiln doesn't gain 5 °C within
   `Thermal_Runaway` minutes. Default 0 (disabled).

## Task list
1. ~~Clone, check out `safety-fixes`, write CLAUDE.md.~~
2. ~~Reproducible build: PlatformIO (keep Arduino IDE compatible if practical), pinned core 3.x and libraries, automated
   `~` placeholder patch, AsyncTCP core 0, GitHub Actions compile on every push. Fix compile errors in `safety-fixes`.~~
3. ~~Contactor defaults: `PID_Window` 20000–30000 ms (pref is uint16, max 65535), `MAX_Temperature` ~1260 °C (upstream 1350 is only the
   MAX31855 limit), a sensible `Thermal_Runaway` value with guidance in pidkiln.conf.~~
   Done: 30000 ms window, PID gains x6 (120/1.2/0.6), 1260 C, runaway 20 min.
4. Remaining safety work, one PR each:
   - ~~Heartbeat GPIO toggled from `Program_Loop` for the external watchdog; it stops on any abort or end.~~ GPIO25, 10 Hz.
   - ~~CT checks: abort on significant current while output is commanded OFF (welded contactor); warn on low current while ON (element failure).~~
   - ~~Latch the alarm output until acknowledged (upstream pulses it for `Alarm_Timeout` seconds).~~
   - ~~Port the thermocouple layer to MAX31856: K/N selectable, fault register, 60 Hz filter, keep the error-grace logic.~~
5. Later: MQTT / Home Assistant, Orton cone-fire presets (rate-adjusted final temp), firing-log export.

## Known issues to keep in mind
- **Command queue (done):** web, LCD and encoder never change program state, the PID or the outputs. They call `Control_Request(CMD_...)`
  (`src/kiln/kiln_control.h`). `Program_Loop` runs `Control_Process()` at the start of each iteration and executes each request if
  `command_allowed()` (tested) passes for the live state. END and ABORT also call `Force_Outputs_Off()` in the requesting task first,
  which keeps working with a hung loop. If the queue is full, END and ABORT fall back to the `Pending_end` / `Pending_abort_err` flags.
  `Control_task_check()` logs any START/END/ABORT/PAUSE/RESUME/load call made outside the control task. **New code must use `Control_Request`.**
- **Cross-task locks** (`LockGuard`, recursive mutexes in PIDKiln.h). Lock order: `LCD_mutex`, then `Program_mutex`.
  - `LCD_mutex` covers the U8g2 buffer. The input task holds it for a whole encoder event; `load_msg` and the web screenshot take it too.
  - `Program_mutex` covers the staged program (`Program[]`, `Program_name/desc`), `Programs_DIR` and the run program (`Program_run*`).
    The control loop is the only writer of the run program, so it reads it without the lock and takes it only to replace it.
  - **The control loop never waits on a UI lock.** It try-locks the LCD (a busy display skips that redraw) and waits at most
    `PROGRAM_LOCK_CONTROL_MS` (500 ms) for a load or Quick Program, which happen only while idle; then it refuses and logs.
  - New code that touches the display or program data from the web or input task must take the matching lock.
- SPIFFS log rotation (`Clean_LOGS`, `Generate_LOGS_INDEX`) runs inside the control loop at program start and end, so it must stay well under the 10 s
  watchdog timeout.
- `SAFETY_Check()` (min/max temp, housing temp, runaway) runs only about every 10 s (`cnt1==6`). Thermocouple read errors abort immediately
  unless `MAX31855_Error_Grace_Count` > 0. Within the grace count the stale `kiln_temp` is kept.
- **Step timing is monotonic:** `Program_calculate_steps` uses `mono_s()` (`esp_timer`) with `step_ended()`, not `time()`. The wall clock is only for display, ETA and logs.
  A ramp's set point is clamped at the step target (`ramp_setpoint`). `Setup_start_date()` only sets the clock once, at boot, and a WiFi reconnect leaves it alone.
- **Temperature freshness:** `Program_Loop` checks `temp_stale()` on every iteration. With no good kiln reading for grace + 3 s during a firing,
  it aborts with error 16. This catches a stopped 1 Hz timer or read path, which the heartbeat and task watchdog can't see.
  `kiln_temp`/`case_temp` start from the first real reading. A MAX31856 that lost its configuration is re-initialised while idle (at most every 10 s).
- **CT windows with a sampling hole** (more than 1 ms, or fewer than 100 samples; usually preemption) are discarded as "no evidence" (`ct_window_ok`).
- **Setup order:** the thermocouple CS pins are driven HIGH in `Setup_Outputs_Safe`, and `Setup_Addons` runs before `Program_Setup` starts the control task.
- `kiln_temp` is low-pass filtered (0.9/0.1 at 1 Hz, about 10 s time constant, `filter_kiln_temp`), which lags the real temperature.
- **Underfire alarm (error 18):** steps are time-based, and the runaway check only needs 5 °C per `Thermal_Runaway` minutes.
  A kiln short of power (worn elements, one element dead) keeps climbing that fast until near its ceiling, so the program runs to
  its end below target (in the model: 80% power ends cone 5 at ~1100 °C; half power from hour 4 at ~800 °C).
  When a program runs to its end with the peak `kiln_temp` (`Program_peak_temp`) more than `UNDERFIRE_TOLERANCE_C` (15, PIDKiln.h)
  below its highest step target (`target_not_reached`, tested), `END_Program` runs as usual and then the alarm latches with
  `PR_ERR_TARGET_NOT_REACHED`; the firing log says so. Judged on the peak, so a controlled-cooling tail doesn't trip it.
  A user End or an abort is not checked. `PID_Temp_Threshold` (e.g. 20) catches it earlier: the kiln stalls in THRESHOLD and aborts with error 13.
- **Contactor wear:** with the 30 s window the control contactor closes about once per window while the PID is between 0 and 100%:
  ~1100 closes per cone 5 firing and ~1400 per bisque in the model. Check the contactor's rated electrical life against that.
- A failed SPIFFS mount returns early from `setup()`. Outputs stay LOW, but the device appears dead with no error shown.
- `disableCore0WDT()/disableCore1WDT()` after the TWDT reconfigure are redundant, and they may log "failed to remove IDLE task".

- **Program files** must be exactly `temp:togo:dwell`. Error codes are shown on the upload page and LCD:
  1 load, 2 line > 15 chars, 3 bad char, 4 temp > MAX_Temperature, 5 bad format, 6 > 40 lines.
  The parser memory bugs and the `togo` = 0 division by zero are fixed (`parse_program_line`, `ramp_rate_per_s`, both tested).
  A `togo` of 0 now means "no ramp": the next dwell step sets the target directly, which is a full-power climb.
- **PID gains scale with `PID_Window`.** The PID output is milliseconds of ON time per window, so a change to the window means multiplying Kp, Ki and Kd by the same ratio.
  Changing `PID_Window` from the web UI during a firing does not update `SetOutputLimits` (it only re-applies the tunings), so the limits stay at the old window.
- **Heater output = `RelayWindow`.** The ON time is latched once per window and clamped to `RELAY_MIN_PULSE_MS` (1000 ms, in PIDKiln.h).
  That gives at most one contactor close per window, and no ON or OFF period shorter than 1 s. PID changes take effect at the next window (up to 30 s later).
  Abort and End still switch the outputs off immediately. Set `RELAY_MIN_PULSE_MS` to 0 only for a direct SSR.
- **Prefs are parsed strictly** (`src/kiln/kiln_config`, tested), from both `pidkiln.conf` and the web form. `Change_prefs_value` rejects a value that is
  not a number or is outside `Pref_limits()`, keeps the previous value and logs it. Unknown keys are logged.
  A `#` only starts a comment at the line start or after whitespace. `Save_prefs` writes `pidkiln.conf.new` and then renames it.
  `Save_prefs` still drops the guidance comments from `pidkiln.conf`. `Thermal_Runaway` is not on the web form; it can only be set in `pidkiln.conf`.
- `LOG_Files_Limit = 0` means unlimited. A bad `Initial_date`/`Initial_time` falls back to 2026-01-01 00:00:00 and logs it.
- `MIN_Temperature` = 10 aborts a firing that starts below 10 °C (an unheated space in winter).
  The `pidkiln.conf` NTP servers and GMT offsets are upstream's (Poland).

## Heartbeat / external watchdog
- `HEARTBEAT_PIN` (GPIO25) toggles at 10 Hz (`HEARTBEAT_HALF_PERIOD_MS` 50) only while a program is active. The toggle is the **last** statement of each
  `Program_Loop` iteration, so a hang anywhere in the loop stops it. The pin is LOW when idle, ended or aborted, and from boot.
- The hardware must fail safe on both a stuck-HIGH and a stuck-LOW pin. Use a charge pump (AC-coupled, so only edges hold the relay)
  or a retriggerable monostable. Either one drives a relay in series with the safety (EMR) contactor coil.
- **Timeout:** it has to cover legitimate loop stalls, mostly SPIFFS log writes (`Add_log_line` every `LOG_Window`) and SPIFFS GC.
  `END_Program` logs `Longest control loop gap during this program: N ms`. Set the timeout to at least 3x the worst N from a full bench
  firing, and at least 1 s. About 2 s is a sensible start. Keep it below `CONTROL_WDT_TIMEOUT_MS` (10 s) so the hardware acts first.
- `BENCH_TEST_HANG_AFTER_S` (PIDKiln.h) builds firmware that deliberately hangs the control loop. **Bench only.** CI fails if it is enabled in the repo.

## Alarm latch
- `AlarmLatch Alarm` (src/kiln) trips on every `ABORT_Program` and at boot after an abnormal reset (TWDT, INT WDT, WDT, panic, brownout).
  `ALARM_PIN` stays HIGH until someone acknowledges it: the web "Acknowledge alarm" button, LCD control screen "Ack!", or a button press
  on the LCD main screen when no program is loaded. The first reason is kept, and the web status line shows it.
- `start_allowed()` refuses Start while the alarm is latched, while a program is active (Start used to restart a running program from step 1)
  and in `PR_NONE`. `Alarm_Timeout` is no longer used.
- **Persisted in NVS** (namespace `pidkiln`, `Persist_*` in PIDKiln_addons.ino):
  - `firing` is set in `START_Program` and cleared in `END_Program`.
  - `alarm` is the latched reason, written by `START_Alarm` and cleared by `ACK_Alarm`.
- **At boot**, `boot_alarm_reason()` (tested) picks what to latch, in this order:
  1. an unacknowledged alarm, with its original reason;
  2. an abnormal reset (error 14);
  3. a firing that was cut short, which covers a plain power loss (error 17).
  
  A firing is never resumed. If NVS doesn't open, the boot log says power loss won't be detected.
- Error numbers (`PROGRAM_ERROR_STATE`): 0 file load, 1 line too long, 2 bad char, 3 too hot, 4 too cold, 5 housing too hot,
  6 TC-A not connected, 7 TC-A error, 8 TC-A probe, 9 TC-B not connected, 10 TC-B error, 11 TC-B probe, 12 user abort,
  13 thermal runaway, 14 abnormal reset, 15 current while OFF, 16 temperature stale, 17 firing interrupted (power loss),
  18 target not reached (program ended underfired; the state is ENDED, not ABORTED). These are not the program-file error codes, which are listed above.

## CT current checks
- **Reading the CT:** GPIO33 (ADC1). `Power_Loop` is the only reader. Every 500 ms it samples `analogReadMilliVolts` for 2 whole mains cycles
  and computes the RMS with the bias removed (`RmsAccumulator`). The result is converted with `CT_AMPS_PER_VOLT`.
- **The checks:** `CurrentCheck` compares the current with the command, (SSR1 AND EMR). Readings within 500 ms of a command change are ignored,
  and so is any reading taken while the command changed mid-window. A result needs 3 readings in a row.
  - **More than `CT_OFF_MAX_A` (2 A, a compile-time constant on purpose) while commanded OFF:** `Power_Loop` sets `CT_Fault`, and `Program_Loop` acts on it.
    During a program it aborts with `PR_ERR_CURRENT_WHEN_OFF` (15), which opens the safety contactor. When idle it latches the alarm.
    ON readings in between don't reset the evidence, so a welded control contactor is caught even when its OFF periods are short.
  - **Less than `CT_On_Min_Current` while commanded ON:** a warning only, logged and counted in the firing log.
- **No CT fitted:** without the CT and its bias divider, GPIO33 floats. The OFF check will then (correctly) latch the alarm. Bench with the CT bias circuit
  fitted, or comment out `ENERGY_MON_PIN`.
- **Known limits:**
  - The CT is on one leg only.
  - With the kiln at 100% there are no OFF periods to check, so a welded control contactor is only caught at the first OFF period or at the end.
  - If both contactors weld, firmware can only alarm. The hardware high-limit has to act.

## MAX31856 thermocouples
- **Driver:** register-level, in PIDKiln_addons.ino, on HSPI (SPI mode 1, 1 MHz). Each read takes all 16 registers in one transaction.
  `decode_max31856` (src/kiln) does the decoding.
- **Configuration:** continuous conversion, open-circuit detection, a `TC_MAINS_HZ` (60) notch filter, no averaging and no cold-junction offset.
  The FAULT pin is not used, so the fault thresholds stay at the chip defaults.
- **Type:** `TC_A_TYPE` / `TC_B_TYPE` are compile-time settings, on purpose. A wrong type reads wrong with no error: a type N probe read as K shows about 135 °C low
  at 1200 °C, so the kiln overfires. A `static_assert` rejects a letter that isn't a type. The type is logged at boot and in every firing log.
- **Errors** map the same way as the MAX31855 ones:
  - **Lost configuration** (CR0/CR1 don't match): `PR_ERR_MAX31A_NC` / `_B_NC`, immediate abort. This covers a missing chip and a chip reset by a glitch
    (it comes back as type K and not converting, so its readings would be stale).
  - **Any fault status bit** (open, OV/UV, out of range, CJ/TC thresholds): logged by name, then the error-grace counter, then `PR_ERR_MAX31A_INT_ERR` / `_B_INT_ERR`.
- **Legacy:** comment out `TC_CHIP_MAX31856` for MAX31855 boards. That code path is unchanged from before.
- **GPIO12 strap:** the MAX31856 SDO is high-impedance while CS is high, so it doesn't drive the strap. A pull-up on the breakout's MISO would.

## Web security
- **Passwords on every write:** every state-changing route and every password-protected file checks `_webAuth()` against the current password.
  Upload and OTA handlers also authenticate **each chunk**, because the request callback (with `_webAuth`) only runs after the whole body.
  Don't use `serveStatic().setAuthentication()`: it copies the password at boot.
- **CSRF:** `_sameOrigin()` checks Origin/Referer on Start, alarm acknowledge, load, prefs, upload and OTA. End, Abort and Pause are never refused on origin.
- **OTA** is refused while a program is active or the alarm is latched. A failed `Update.begin`/`write` aborts the update.
- **Program uploads** are written to `UPLOAD_TMP_NAME`, validated, then renamed. A failed upload leaves the existing file alone.
- **Escaping:** program and log descriptions and string prefs are HTML-escaped (`html_escape`). Names must pass `valid_filename()` before they are echoed.
- **Still open:**
  - The defaults `admin`/`hotashell` (web) and AP `hotashell` are public. Boot logs a warning, but nothing enforces a change.
  - HTTP is plain text.
  - The prefs page echoes the passwords.

## Bench testing (required for each safety feature)
Use LEDs or a lamp load on the relay-driver outputs, never the kiln. Scope or log-analyze the SSR1, EMR, ALARM and heartbeat pins.
- Heartbeat: scope GPIO25 together with EMR and SSR1.
  1. At boot and reset it is LOW with no glitches. Starting a program starts 10 Hz (EMR closes at the same time).
     End, web abort, LCD abort and a thermocouple-unplug abort each make it LOW within about 10 ms, with no more edges.
  2. Size the timeout: run a full lamp-load program with `LOG_Window` at your real setting and read the
     "Longest control loop gap" from the serial log or syslog.
  3. With the external watchdog fitted, hold the ESP32 in reset (EN to GND) mid-program. The safety contactor must drop within the timeout.
- Watchdog: flash a bench build with `-DBENCH_TEST_HANG_AFTER_S=60` and start a program on the lamp load.
  - After 60 s the log prints "BENCH TEST: hanging control loop" and the heartbeat stops at whatever level it had.
  - The external watchdog must drop the safety contactor within its timeout, even if SSR1 was frozen ON.
  - The task watchdog then resets the ESP32 within 10 s. After the reset, outputs are LOW, the program is not resumed, and the reset reason is logged.
  - Re-flash normal firmware afterwards.
- Thermocouple: unplug it mid-run, which must abort, turn both outputs OFF and raise the alarm. Test with grace = 0 and grace > 0.
- MAX31856:
  1. **Boot log** shows "MAX31856 ThermocoupleA: type K, 60 Hz rejection" (and B). At room temperature the reading is plausible and steady,
     with the heat gun or a lighter raising it.
  2. **Open:** unplug the thermocouple. The log shows "fault 0x01: OPEN", and after the grace count the program aborts with error 7 (B: 10).
  3. **Lost configuration:** pull the board's VIN briefly mid-run, or disconnect its CS. That must abort immediately with error 6 (B: 9), with no grace.
  4. **Type check:** with a known K probe, build with `TC_A_TYPE 'N'`. The reading at a heat-gun temperature must differ visibly
     (it reads higher, since K at the same EMF is the hotter type), which shows the type setting takes effect. Re-flash with the right type.
  5. **Noise:** run a lamp-load program with the contactors cycling and compare the temperature trace with the old MAX31855 run. There should be no spikes at switching.
- Alarm latch:
  1. Abort from the web page: ALARM_PIN goes HIGH and stays HIGH (wait at least a minute). The web status shows "ALARM (error 12)".
  2. With the alarm latched, press Start on the web page and on the LCD. Nothing starts and the outputs stay OFF. Acknowledge, and ALARM goes LOW and Start works.
  3. With the hang build, let the task watchdog reset the board. After boot, ALARM is HIGH with error 14 and must be acknowledged.
     The ALARM pin glitches LOW briefly during boot until the alarm is asserted, so check this on the scope.
  4. Power-cycle with no program running. No alarm is raised.
  5. Start a lamp-load program, then pull the power. On power-up, ALARM is HIGH with error 17, nothing restarts, and both outputs stay LOW. Acknowledge it.
  6. Abort a program (error 12) and power-cycle before acknowledging. The alarm comes back as error 12.
- Underfire alarm: load the one-line program `60:5:1` (60 °C in 5 min, 1 min dwell) and keep the thermocouple at room temperature,
  away from the lamp. The program ends after 6 min (before the 20 min runaway window). Both outputs go OFF, ALARM goes HIGH with error 18,
  Start is refused until acknowledged, and the firing log shows "did not reach its target". Repeat with a heat gun holding the
  thermocouple above 50 °C through the dwell: no alarm.
- Runaway: disconnect the lamp load or pull the thermocouple from the heat source while heat is requested. Expect an abort after `Thermal_Runaway` minutes.
- Force `PR_THRESHOLD`, then abort and "End" from web and LCD. Both outputs must go OFF.
- Command queue:
  1. Start, pause, resume, end, abort and acknowledge from both the web page and the LCD. Each takes effect within about 10 ms.
     The serial log shows no "called outside the control task" errors.
  2. Mid-firing, Load and Quick Program are refused ("Command 7/8 refused in state 2").
  3. With the bench hang build, press web Abort after the hang. SSR1 and EMR must go LOW at once, from the web task.
- Locks:
  1. During a lamp-load firing on main view 1 and 2, spin the encoder through menus for a minute. No display corruption,
     the main view doesn't draw over a menu, and the "Longest control loop gap" at the end is no worse than without the UI use.
  2. While idle, load programs from the web and the LCD in quick succession and refresh the chart page. No crash, no "lock timeout" in the log.
  3. Download a screenshot (web) while scrolling a menu. The image is a whole screen, never half-drawn.
- CT checks: lamp load through the contactors, with the CT around one lamp lead. Use several turns through the CT to get a meaningful current from a lamp.
  1. **Calibrate:** compare "CT: x A" in the debug log with a clamp meter, and adjust `CT_AMPS_PER_VOLT`.
     With the outputs OFF, the reading must stay well below 2 A (noise floor).
  2. **Welded contactor:** bridge the control contactor's load contacts mid-program, which simulates a weld. Within about 3 s of the next OFF period,
     the program aborts with error 15, EMR opens and the alarm latches.
     Leave the bridge on with the program ended: the alarm re-latches after each acknowledge while current flows.
  3. **Element failure:** set `CT_On_Min_Current` above the lamp current. While ON, the "WARNING: heater current" log appears once per episode,
     and the firing log shows the count.
  4. **No false trips:** run a full lamp-load program with the 30 s window and the 1 s minimum pulse. There must be no error 15 and no warnings at a correct threshold.
- Over-temperature: lower `MAX_Temperature` below ambient + heat-gun temperature. Expect `PR_ERR_TOO_HOT`.
- Reset / brownout / power-cycle: scope the output pins through reset and boot. They must never glitch high.
