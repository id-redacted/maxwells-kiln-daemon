/*
** Pure safety / control logic - no Arduino, FreeRTOS or hardware dependencies.
**
** Everything here is called from the sketch (.ino files) with values the sketch reads from globals,
** preferences, millis() and the hardware; it returns decisions, and the sketch acts on them (logs, aborts,
** switches outputs). Keep it that way: no globals, no I/O, so it can be unit-tested on the host
** (test/test_native_*, `pio test -e native`).
*/
#pragma once
#include <stdint.h>
#include "kiln_types.h"

/*
** Alarm latch. trip() on every abort and after an abnormal reset; the ALARM output follows `latched` and stays on
** until a human acknowledges it (web "Acknowledge alarm", LCD "Ack alarm"). The first reason is kept (root cause).
** While latched no program can be started.
*/
struct AlarmLatch {
  bool latched = false;
  uint8_t reason = 0;      // PROGRAM_ERROR_STATE of the first trip

  void trip(uint8_t why);
  void acknowledge();
};

// Which alarm to latch at boot (0 = none). Inputs persisted in NVS: firing_flag (set at START, cleared at END/ABORT)
// and stored_alarm (the latched reason, cleared on acknowledge). An unacknowledged alarm comes back with its
// original reason; otherwise an abnormal reset, otherwise a firing that was cut short (power loss).
inline uint8_t boot_alarm_reason(bool firing_flag, uint8_t stored_alarm, bool abnormal_reset){
  if(stored_alarm) return stored_alarm;
  if(abnormal_reset) return PR_ERR_ABNORMAL_RESET;
  if(firing_flag) return PR_ERR_FIRING_INTERRUPTED;
  return 0;
}

// May a program be started? Not while one is active (pause/resume is separate), not without a loaded program
// (PR_NONE), and not while the alarm is latched.
bool start_allowed(PROGRAM_RUN_STATE state, bool alarm_latched);

/*
** Thermal runaway / heating failure detection (Thermal_Runaway preference, minutes, 0 = disabled).
** While the controller is asking for heat (set temperature RUNAWAY_MIN_DELTA+ above kiln temperature), the kiln
** must gain RUNAWAY_MIN_RISE within the window - otherwise update() returns true (caller aborts).
** Each RUNAWAY_MIN_RISE of progress restarts the window. Catches failed elements, a dislodged thermocouple
** (reads low while the heater runs at 100%) and an open contactor/relay.
*/
#define RUNAWAY_MIN_DELTA 5.0   // C - set_temp must be this much above kiln_temp to count as "heating"
#define RUNAWAY_MIN_RISE  5.0   // C - required rise within the window

struct RunawayDetector {
  uint32_t start_ms = 0;   // 0 = window not running
  double base_temp = 0;

  void reset();
  // Returns true when the window expired without enough rise. Does not reset itself after tripping.
  bool update(uint32_t now_ms, double set_temp, double kiln_temp, uint16_t window_min);
};

/*
** Temperature limits (MIN_Temperature, MAX_Temperature, MAX_Housing_Temperature).
** too_cold and too_hot are exclusive (too_cold wins); housing is checked independently.
*/
struct LimitResult {
  bool too_cold;
  bool too_hot;
  bool housing_too_hot;
};
LimitResult check_limits(double kiln_temp, double case_temp, double min_temp, double max_temp, double max_housing_temp);

/*
** Thermocouple read-error grace counter (MAX31855_Error_Grace_Count).
** grace_on_error(): true = abort now. false = error tolerated, counter incremented, keep the old reading.
** grace_on_ok(): a good reading decrements the counter by one.
*/
bool grace_on_error(uint8_t &errors, uint8_t grace_count);
void grace_on_ok(uint8_t &errors);

/*
** Time-proportioned relay window (PID_Window ms) for a mechanical contactor.
**
** The ON time is latched once at the start of each window from the PID output (ms) and clamped by
** relay_on_time(): shorter than min_pulse_ms -> OFF for the whole window; an OFF gap shorter than min_pulse_ms ->
** ON for the whole window. So per window the contactor closes at most once, every ON and OFF period lasts at
** least min_pulse_ms, and a full output gives no gap at window boundaries. A PID output that changes mid-window
** takes effect at the next window (<= one window of delay) - aborts/ends don't wait: they switch outputs off directly.
** Unsigned arithmetic - correct across the millis() wrap at ~49.7 days.
*/
// ON time (ms) to use for a window. Returns window_ms+1 for "ON the whole window". NaN/negative -> 0.
uint32_t relay_on_time(double pid_on_ms, uint16_t window_ms, uint16_t min_pulse_ms);

struct RelayWindow {
  uint32_t start_ms = 0;
  uint32_t on_ms = 0;        // latched ON time for the current window
  bool latched = false;

  void begin(uint32_t now_ms);   // program start: first window starts now, latched at the next update()
  // Returns true if the heater output should be ON at now_ms. Advances at most one window per call.
  bool update(uint32_t now_ms, uint16_t window_ms, double pid_on_ms, uint16_t min_pulse_ms);
};

/*
** Heartbeat for the external hardware watchdog (HEARTBEAT_PIN).
** While a program is active the output toggles every half_period_ms - called at the END of each Program_Loop
** iteration, so it only toggles if the whole loop (temperature read, safety checks, PID, relay) keeps running.
** Inactive (ended, aborted, never started) -> LOW and no edges, so the external watchdog drops the safety contactor.
** Starts with a rising edge as soon as a program becomes active. max_gap_ms = longest interval between update()
** calls during the current firing - use it to size the hardware watchdog timeout (see CLAUDE.md, bench tests).
*/
struct Heartbeat {
  bool level = false;
  bool running = false;
  uint32_t last_toggle_ms = 0;
  uint32_t last_update_ms = 0;
  uint32_t max_gap_ms = 0;

  bool update(uint32_t now_ms, bool active, uint16_t half_period_ms);   // returns the pin level
};

/*
** Current transformer (CT clamp on one heater leg).
** RmsAccumulator: RMS of the AC part of a sampled signal (mean removed, so the ADC bias doesn't matter).
** Feed it whole mains cycles of samples.
*/
struct RmsAccumulator {
  uint32_t n = 0;
  double sum = 0, sumsq = 0;

  void add(double x){ n++; sum+=x; sumsq+=x*x; }
  void reset(){ n=0; sum=sumsq=0; }
  double rms() const;
};

/*
** CurrentCheck: compares measured heater current with what the outputs command.
**   heater_cmd_on   = control (SSR1) AND safety (EMR) outputs are both ON
**   ms_since_change = time between the last change of that command and the START of this measurement window;
**                     readings closer than settle_ms to a change are ignored (contactor travel, window overlap).
** CT_CURRENT_WHEN_OFF: more than off_max_a while commanded OFF, for `confirm` settled readings in a row
**   (welded/stuck contactor, wiring fault). ON readings in between don't reset it, so a welded control contactor is
**   still caught when its OFF periods are short. Reported on every reading while it persists. Cannot be disabled.
** CT_LOW_CURRENT_WHEN_ON: less than on_min_a while commanded ON for `confirm` settled readings (failed element,
**   contactor not closing, blown fuse). A warning - reported once per episode. on_min_a = 0 disables it.
*/
#define CT_OK                  0
#define CT_CURRENT_WHEN_OFF    1
#define CT_LOW_CURRENT_WHEN_ON 2

struct CurrentCheck {
  uint8_t off_count = 0;
  uint8_t low_count = 0;
  bool low_reported = false;

  uint8_t update(double irms_a, bool heater_cmd_on, uint32_t ms_since_change,
                 double off_max_a, double on_min_a, uint32_t settle_ms, uint8_t confirm);
};

/*
** MAX31856 thermocouple converter - register decoding (the SPI driver is in PIDKiln_addons.ino).
** The driver reads all 16 registers (0x00..0x0F) in one transaction; decode_max31856 checks that the chip still has
** OUR configuration (CR0, CR1) before trusting anything: a missing chip reads all 0/1, and a chip reset by a supply
** glitch comes back as type K, NOT converting - its temperature registers would then be stale.
**   TC_NO_CHIP: config mismatch - no reading (handled like "MAX31855 did not respond": immediate abort)
**   TC_FAULT:   any Fault Status Register bit (open thermocouple, over/under-voltage, out of range, CJ/TC thresholds)
**               - goes through the error-grace counter like the MAX31855 faults
*/
constexpr uint8_t tc_type_code(char t){      // CR1 TC TYPE field; 0xFF = not a thermocouple type
  return (t=='B'||t=='b')?0 : (t=='E'||t=='e')?1 : (t=='J'||t=='j')?2 : (t=='K'||t=='k')?3 :
         (t=='N'||t=='n')?4 : (t=='R'||t=='r')?5 : (t=='S'||t=='s')?6 : (t=='T'||t=='t')?7 : 0xFF;
}
// CR0: continuous conversion (0x80), open-circuit detection OCFAULT=01 (0x10, thermocouple + leads < 5 kOhm),
// comparator fault mode, cold junction on, mains rejection 60 Hz (bit0=0) or 50 Hz (bit0=1)
#define MAX31856_CR0_EXPECTED(hz) ((uint8_t)(0x90 | ((hz)==50 ? 0x01 : 0x00)))
#define MAX31856_CR0_FAULTCLR 0x02   // self-clearing, ignored when comparing

#define TC_OK      0
#define TC_FAULT   1
#define TC_NO_CHIP 2

struct TcReading {
  uint8_t status;
  uint8_t sr;       // Fault Status Register
  double tc_c;      // linearized thermocouple temperature (C), 1/128 C resolution
  double cj_c;      // cold junction (chip) temperature (C)
};

TcReading decode_max31856(const uint8_t regs[16], uint8_t expect_cr0, uint8_t expect_cr1);
// Space-separated names of the set SR bits, e.g. "OPEN" or "TC_RANGE OV/UV"; always terminated
void max31856_fault_text(uint8_t sr, char *buf, unsigned len);

/*
** Program step timing - on a MONOTONIC seconds counter (esp_timer), never the wall clock: an NTP sync or a clock
** reset mid-firing used to end steps early (full-power climb, short dwell) or never (endless dwell, ramp past target).
*/
// Has the step [start_s, end_s] ended at now_s? Strictly after end; a counter below start never ends it.
inline bool step_ended(int64_t start_s, int64_t end_s, int64_t now_s){
  return now_s >= start_s && now_s > end_s;
}
// Next ramp set point: set_c + incr_c, but never beyond the step target in the direction of the ramp
// (a late step end holds the set point at the target instead of climbing on).
double ramp_setpoint(double set_c, double incr_c, double target_c);

/*
** Temperature freshness: the 1 Hz read can stop (dead timer, stuck read) while the loop - and so the heartbeat and
** the task watchdog - keep running. Within the error-grace count a stale kiln_temp is kept on purpose; beyond
** grace + 3 s without a good reading the firing must abort. millis() wrap-safe.
*/
inline bool temp_stale(uint32_t now_ms, uint32_t last_ok_ms, uint8_t grace){
  return (uint32_t)(now_ms-last_ok_ms) > ((uint32_t)grace+3u)*1000u;
}
// A CT measurement window is evidence only if it was sampled densely, without a hole (preemption by the control task)
#define CT_MIN_SAMPLES 100
#define CT_MAX_GAP_US 1000
inline bool ct_window_ok(uint32_t samples, uint32_t max_gap_us){
  return samples>=CT_MIN_SAMPLES && max_gap_us<=CT_MAX_GAP_US;
}

/*
** Program file line "temp:togo:dwell" (degrees C : minutes : minutes).
** Exactly three non-empty fields of 1-5 digits, each <= 65535, temp <= max_temp. Reads exactly `len` bytes (no NUL
** needed). On failure out[] is all zero. Result codes are shown to the user (web upload page / LCD "Error: n"):
*/
#define PRG_LINE_OK         0
//      1 = file open / no program selected, 2 = line longer than 15 chars (Load_program)
#define PRG_LINE_BAD_CHAR   3   // anything other than 0-9 and ':'
#define PRG_LINE_TOO_HOT    4   // temperature above MAX_Temperature
#define PRG_LINE_BAD_FORMAT 5   // not exactly three fields, empty field, more than 5 digits or value > 65535
//      6 = more than MAX_PRG_LENGTH program lines (add_program_line)
uint8_t parse_program_line(const char *line, uint8_t len, uint16_t max_temp, uint16_t out[3]);

/*
** Setpoint change per second for a ramp from `from_temp` to `to_temp` in `togo_min` minutes.
** togo_min == 0 returns 0 (no ramp; the following dwell step sets the target directly) instead of dividing by zero.
*/
float ramp_rate_per_s(double from_temp, double to_temp, uint16_t togo_min);
