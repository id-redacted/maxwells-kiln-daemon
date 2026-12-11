/*
** Control commands. Web (AsyncTCP task) and LCD/encoder (input task) never change program state or outputs
** themselves: they queue a ControlRequest, and Program_Loop - the only task that changes program state and drives
** the outputs - executes it at the start of its next iteration (<= 10 ms later). command_allowed() is the rule
** table it applies; the requesting side may use it for UI feedback, but the loop re-checks with the live state.
*/
#ifndef KILN_CONTROL_H
#define KILN_CONTROL_H

#include <stdint.h>
#include "kiln_types.h"
#include "kiln_safety.h"

typedef enum : uint8_t {
  CMD_NONE = 0,
  CMD_START,      // start the loaded program
  CMD_RESUME,     // PAUSED -> RUNNING
  CMD_PAUSE,      // RUNNING -> PAUSED (keeps holding the current set point)
  CMD_END,        // end cleanly
  CMD_ABORT,      // abort with error `arg` (user abort = PR_ERR_USER_ABORT)
  CMD_ACK_ALARM,  // acknowledge a latched alarm
  CMD_LOAD,       // copy the staged program (Load_program) into the run program
  CMD_QUICK,      // one-step quick program: temp, togo, dwell
  CMD_RETUNE,     // apply PID gains from prefs to the running program
} CONTROL_CMD;

struct ControlRequest {
  CONTROL_CMD cmd;
  uint8_t arg;
  uint16_t temp, togo, dwell;
};

bool command_allowed(CONTROL_CMD cmd, PROGRAM_RUN_STATE state, bool alarm_latched);

// END and ABORT also open both contactors immediately in the requesting task, before queueing: defence in depth for
// a hung control loop (the external watchdog is the real protection there).
inline bool command_opens_outputs(CONTROL_CMD cmd){ return cmd==CMD_END || cmd==CMD_ABORT; }

#endif
