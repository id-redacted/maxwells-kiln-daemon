/*
** Program state and error enums - plain C++, no Arduino dependencies, so they can be unit-tested natively.
** Moved unchanged from PIDKiln.h.
*/
#pragma once

typedef enum { // program run states
  PR_NONE,
  PR_READY,
  PR_RUNNING,
  PR_PAUSED,
  PR_ABORTED,
  PR_ENDED,
  PR_THRESHOLD,
  PR_end
} PROGRAM_RUN_STATE;

/*
**  Program errors:
*/
typedef enum {
  PR_ERR_FILE_LOAD,       // failed to load file
  PR_ERR_TOO_LONG_LINE,   // program line too long (there is error probably in the line - it should be max. 1111:1111:1111 - so 14 chars, if there where more PIDKiln will throw error without checking why
  PR_ERR_BAD_CHAR,        // not allowed character in program (only allowed characters are numbers and separator ":")
  PR_ERR_TOO_HOT,         // exceeded max temperature defined in MAX_Temp
  PR_ERR_TOO_COLD,        // temperature redout below MIN_Temp
  PR_ERR_TOO_HOT_HOUSING, // housing temperature exceeded
  PR_ERR_MAX31A_NC,       // MAX31855 A not connected
  PR_ERR_MAX31A_INT_ERR,  // failed to read MAX31855 internal temperature on kiln
  PR_ERR_MAX31A_KPROBE,   // failed to read K-probe temperature on kiln
  PR_ERR_MAX31B_NC,       // MAX31855 B not connected
  PR_ERR_MAX31B_INT_ERR,  // failed to read MAX31855 internal temperature on case
  PR_ERR_MAX31B_KPROBE,   // failed to read K-probe temperature on case
  PR_ERR_USER_ABORT,      // user aborted
  PR_ERR_THERMAL_RUNAWAY, // heating requested but temperature did not rise within Thermal_Runaway minutes (failed element, dislodged thermocouple)
  PR_ERR_ABNORMAL_RESET,  // ESP32 came up after a watchdog/panic/brownout reset - a firing may have been cut short
  PR_ERR_CURRENT_WHEN_OFF,// CT measured heater current while the outputs command it OFF (welded contactor, wiring fault)
  PR_ERR_TEMP_STALE,      // no good kiln temperature reading for grace + 3 s while firing (read path stopped)
  PR_ERR_FIRING_INTERRUPTED, // booted with the persisted "firing" flag set: power loss / reset mid-firing
  PR_ERR_TARGET_NOT_REACHED, // program ran to its end, but the kiln never got within UNDERFIRE_TOLERANCE_C of its peak target
  PR_ERR_end
} PROGRAM_ERROR_STATE;

// Active = the heater may be on (PID is driving the relay). Every "is a program running" check that
// matters for safety must use this, so PR_THRESHOLD can't be forgotten again.
inline bool program_is_active(PROGRAM_RUN_STATE s){
  return s==PR_RUNNING || s==PR_PAUSED || s==PR_THRESHOLD;
}

// The in-memory program may only be replaced (loaded, quick program) while nothing is firing
inline bool load_allowed(PROGRAM_RUN_STATE s){
  return !program_is_active(s);
}
