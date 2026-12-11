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
- `PIDKiln_addons.ino`: relay/EMR/alarm outputs, `Setup_Outputs_Safe`, MAX31855 reads with error-grace logic, EmonLib energy meter.
- `PIDKiln_http.ino`: ESPAsyncWebServer handlers and template processor (placeholder char `~`).
- `PIDKiln_LCD.ino` / `PIDKiln_input.ino`: ST7920 128x64 LCD (U8g2, HW SPI on VSPI) and rotary encoder.
- `PIDKiln_prefs.ino`: preference defaults, which `data/etc/pidkiln.conf` on SPIFFS overrides.
- `PIDKiln_logs.ino`: firing logs on SPIFFS and log rotation.
- `data/`: SPIFFS image (web UI, `etc/pidkiln.conf`, `programs/`).
- `OTA_Install/`: **upstream prebuilt binaries**. These are not built from this fork, so don't flash them.

Program states: `PR_NONE, PR_READY, PR_RUNNING, PR_PAUSED, PR_THRESHOLD, PR_ABORTED, PR_ENDED`.
**Active (heater may be on) = RUNNING, PAUSED, THRESHOLD.** Any check of "is a program active" must include all three.

## Build
- Status: **`safety-fixes` has never been compiled.** Making it build reproducibly is task 2 (below).
- Target: ESP32 Arduino core 3.x, ESP32-WROVER (PSRAM). Libraries: ESPAsyncWebServer + AsyncTCP, PID_v1, U8g2, Syslog
  (arcao), EmonLib, and Saur0o0n's MAX31855 fork (second HW SPI). Pin every version.
- ESPAsyncWebServer must have `TEMPLATE_PLACEHOLDER '~'` (WebResponseImpl.h). Do this with a build script or a vendored, patched copy, never by hand.
- Build AsyncTCP with `-DCONFIG_ASYNC_TCP_RUNNING_CORE=0`, so the network stays on core 0 and the control loop has core 1.

## Hardware design (target)
- ESP32-WROVER. Pins: SSR1 (control) GPIO19, EMR (safety) GPIO21, ALARM GPIO26; HSPI MOSI13/MISO12/CLK14;
  thermocouple CS 27 (A, kiln) / 15 (B, housing); encoder 34/35/32.
- Thermocouple: 8-gauge ceramic-sheathed type K or N. Planned move from MAX31855 to MAX31856 (60 Hz rejection, fault register, K/N/S).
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
2. Reproducible build: PlatformIO (keep Arduino IDE compatible if practical), pinned core 3.x and libraries, automated
   `~` placeholder patch, AsyncTCP core 0, GitHub Actions compile on every push. Fix compile errors in `safety-fixes`.
3. Contactor defaults: `PID_Window` 20000–30000 ms (pref is uint16, max 65535), `MAX_Temperature` ~1260 °C (upstream 1350 is only the
   MAX31855 limit), a sensible `Thermal_Runaway` value with guidance in pidkiln.conf.
4. Remaining safety work, one PR each:
   - Heartbeat GPIO toggled from `Program_Loop` for the external watchdog; it stops on any abort or end.
   - CT checks: abort on significant current while output is commanded OFF (welded contactor); warn on low current while ON (element failure).
   - Latch the alarm output until acknowledged (upstream pulses it for `Alarm_Timeout` seconds).
   - Port the thermocouple layer to MAX31856: K/N selectable, fault register, 60 Hz filter, keep the error-grace logic.
5. Later: MQTT / Home Assistant, Orton cone-fire presets (rate-adjusted final temp), firing-log export.

## Known issues to keep in mind
- **Unlocked shared state:** HTTP handlers (AsyncTCP task) call `START/END/ABORT/PAUSE_Program` and edit the program-state globals
  while `Program_Loop` reads them. `END_Program` (SPIFFS log close) can run in the AsyncTCP task. Proposed fix: a FreeRTOS command
  queue into the control task, so that only `Program_Loop` mutates program state and touches outputs.
- **U8g2 is used from two tasks:** `Program_Loop` redraws the main view and the input task drives menus. There's no mutex.
- SPIFFS log rotation (`Clean_LOGS`, `Generate_LOGS_INDEX`) runs inside the control loop at program start and end, so it must stay well under the 10 s
  watchdog timeout.
- `SAFETY_Check()` (min/max temp, housing temp, runaway) runs only about every 10 s (`cnt1==6`). Thermocouple read errors abort immediately
  unless `MAX31855_Error_Grace_Count` > 0. Within the grace count the stale `kiln_temp` is kept.
- `kiln_temp` is low-pass filtered (0.9/0.1 at 1 Hz, about 10 s time constant), which lags the real temperature.
- A failed SPIFFS mount returns early from `setup()`. Outputs stay LOW, but the device appears dead with no error shown.
- `disableCore0WDT()/disableCore1WDT()` after the TWDT reconfigure are redundant, and they may log "failed to remove IDLE task".

## Bench testing (required for each safety feature)
Use LEDs or a lamp load on the relay-driver outputs, never the kiln. Scope or log-analyze the SSR1, EMR, ALARM and heartbeat pins.
- Watchdog: force a control-loop hang (debug hook: infinite loop in `Program_Loop`). Expect a TWDT reset within 10 s, outputs LOW,
  no resume, and the reset reason logged. With the hardware watchdog fitted, the safety contactor must drop even if the ESP32 stays hung.
- Thermocouple: unplug it mid-run, which must abort, turn both outputs OFF and raise the alarm. Test with grace = 0 and grace > 0.
- Runaway: disconnect the lamp load or pull the thermocouple from the heat source while heat is requested. Expect an abort after `Thermal_Runaway` minutes.
- Force `PR_THRESHOLD`, then abort and "End" from web and LCD. Both outputs must go OFF.
- Over-temperature: lower `MAX_Temperature` below ambient + heat-gun temperature. Expect `PR_ERR_TOO_HOT`.
- Reset / brownout / power-cycle: scope the output pins through reset and boot. They must never glitch high.
