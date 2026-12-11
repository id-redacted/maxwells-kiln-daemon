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
** Time-proportioned relay window (PID_Window ms). Advances window_start by one window when it has elapsed,
** and returns true if the heater output should be ON at `now_ms` for a PID output of `on_time_ms`.
** Unsigned arithmetic - correct across the millis() wrap at ~49.7 days.
*/
bool relay_window_update(uint32_t now_ms, uint32_t &window_start_ms, uint16_t window_ms, double on_time_ms);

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
