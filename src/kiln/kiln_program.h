/*
** Program step sequencing (ramp -> dwell -> next step), extracted from Program_calculate_steps so the host firing
** simulation (test/test_native_firing) runs exactly the firmware's logic. No Arduino, globals, logging or I/O.
*/
#ifndef KILN_PROGRAM_H
#define KILN_PROGRAM_H

#include <stdint.h>
#include "kiln_types.h"

struct PROGRAM {        // one program file line "temp:togo:dwell"
  uint16_t temp;        // target, C
  uint16_t togo;        // ramp time to reach it, minutes (0 = no ramp, the dwell sets the target directly)
  uint16_t dwell;       // hold at target, minutes
};

// What a StepSequencer::tick() did; the caller logs, recalculates the ETA or ends the program accordingly.
typedef enum : uint8_t {
  STEP_IDLE = 0,       // between 10 s evaluations (set point only ramped)
  STEP_EVALUATED,      // 10 s evaluation ran, same step
  STEP_PAUSED,         // PR_PAUSED: step end pushed back 10 s
  STEP_THRESHOLD,      // kiln outside +/-threshold of the set point: state set to PR_THRESHOLD, step end pushed back 10 s
  STEP_NEW_RAMP,       // entered the ramp of the next step (ETA: normal)
  STEP_NEW_DWELL,      // entered the dwell of the current step (ETA: dwell)
  STEP_END,            // past the last step - the caller ends the program
} STEP_ACTION;

struct StepSequencer {
  int64_t step_start = 0, next_step_end = 0;   // monotonic seconds
  uint16_t cnt2 = 1;
  bool is_it_dwell = false;

  // Program start: step = -1, the first step is entered by the tick() that follows.
  void start(int64_t now_s, int &step);
  // Once per second while a program is active. May change state (RUNNING <-> THRESHOLD), step, set_temp and temp_incr.
  // threshold < 0 disables the threshold hold (PID_Temp_Threshold).
  STEP_ACTION tick(int64_t now_s, const PROGRAM *prog, uint16_t size, double kiln_temp, int16_t threshold,
                   PROGRAM_RUN_STATE &state, int &step, double &set_temp, float &temp_incr);
};

/*
** Underfire check at the end of a program. Steps are time-based, so a kiln short of power (worn or dead element) ends
** the program on time but below target. The firmware latches the alarm (PR_ERR_TARGET_NOT_REACHED) when the peak
** measured kiln temperature of the whole firing stayed more than tolerance_c below the program's highest target.
** Judged on the peak, so a controlled-cooling tail after the top temperature doesn't count against it.
*/
uint16_t program_peak_target(const PROGRAM *prog, uint16_t size);
inline bool target_not_reached(double peak_measured_c, const PROGRAM *prog, uint16_t size, double tolerance_c){
  return size > 0 && peak_measured_c < program_peak_target(prog, size) - tolerance_c;
}

// Kiln temperature low-pass filter applied to each 1 Hz thermocouple reading (~10 s time constant)
inline double filter_kiln_temp(double prev_c, double reading_c){ return prev_c*0.9 + reading_c*0.1; }

#endif
