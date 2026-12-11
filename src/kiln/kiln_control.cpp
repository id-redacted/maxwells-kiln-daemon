#include "kiln_control.h"

bool command_allowed(CONTROL_CMD cmd, PROGRAM_RUN_STATE state, bool alarm_latched){
  switch(cmd){
    case CMD_START:     return start_allowed(state, alarm_latched);
    case CMD_RESUME:    return state==PR_PAUSED && !alarm_latched;
    case CMD_PAUSE:     return state==PR_RUNNING;
    case CMD_END:
    case CMD_ABORT:
    case CMD_RETUNE:    return program_is_active(state);
    case CMD_ACK_ALARM: return alarm_latched;
    case CMD_LOAD:
    case CMD_QUICK:     return load_allowed(state);
    default:            return false;
  }
}
