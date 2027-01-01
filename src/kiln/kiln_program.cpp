#include "kiln_program.h"
#include "kiln_safety.h"

void StepSequencer::start(int64_t now_s, int &step){
  step = -1;
  step_start = now_s;
  next_step_end = step_start - 1;   // there was no previous step - so it has ended now
  cnt2 = 999;                       // evaluate (enter the first step) on the next tick
  is_it_dwell = false;
}

STEP_ACTION StepSequencer::tick(int64_t now_s, const PROGRAM *prog, uint16_t size, double kiln_temp, int16_t threshold,
                                PROGRAM_RUN_STATE &state, int &step, double &set_temp, float &temp_incr){
STEP_ACTION act = STEP_IDLE;

  cnt2++;
  if(cnt2 > 10){
    cnt2 = 1;
    act = STEP_EVALUATED;

    if(state == PR_PAUSED){          // paused: hold the step, push its end back
      next_step_end += 10;           // not precise but enough
      return STEP_PAUSED;
    }

    if(threshold > -1 && set_temp != 0){   // set point must be within kiln_temp +/- threshold, else hold the step
      if(kiln_temp + threshold < set_temp || kiln_temp - threshold > set_temp){
        state = PR_THRESHOLD;
        next_step_end += 10;
        return STEP_THRESHOLD;
      }else if(state == PR_THRESHOLD) state = PR_RUNNING;
    }

    if(step_ended(step_start, next_step_end, now_s)){
      if(!is_it_dwell){              // finished a full step (ramp + dwell), or this is the first one
        step++;
        if(step >= (int)size) return STEP_END;
        is_it_dwell = true;
        step_start = now_s;
        next_step_end = step_start + (int64_t)prog[step].togo*60;
        if(step > 0){
          temp_incr = ramp_rate_per_s(prog[step-1].temp, prog[step].temp, prog[step].togo);
        }else{
          set_temp = kiln_temp;
          temp_incr = ramp_rate_per_s(kiln_temp, prog[step].temp, prog[step].togo);
        }
        act = STEP_NEW_RAMP;
      }else{
        is_it_dwell = false;
        temp_incr = 0;
        step_start = now_s;
        next_step_end = step_start + (int64_t)prog[step].dwell*60;
        set_temp = prog[step].temp;
        act = STEP_NEW_DWELL;
      }
    }
  }

  // ramp the set point - never past this step's target (a late step end holds it there)
  if(state != PR_PAUSED && state != PR_THRESHOLD && step >= 0 && step < (int)size)
    set_temp = ramp_setpoint(set_temp, temp_incr, prog[step].temp);
  return act;
}

uint16_t program_peak_target(const PROGRAM *prog, uint16_t size){
uint16_t peak = 0;
  for(uint16_t i = 0; i < size; i++) if(prog[i].temp > peak) peak = prog[i].temp;
  return peak;
}
