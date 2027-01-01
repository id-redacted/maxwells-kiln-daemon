/*
** Host firing simulation: runs the firmware's control path against KilnModel.
**
** Mirrors Program_Loop / START_Program / SAFETY_Check (PIDKiln_program.ino) using the same code the firmware runs:
**   StepSequencer (steps, ramps, THRESHOLD), filter_kiln_temp, the real PID library (br3ttb/PID 1.2.1, set up as in
**   START_Program), RelayWindow (30 s window, 1 s minimum pulse), RunawayDetector and check_limits (every 9 s, as the
**   cnt1 counter does). Not simulated: the web/LCD, logging, the CT, thermocouple faults (the driver is tested
**   separately), the heartbeat and the hardware safety layer.
** If you change that control path in the firmware, change it here too.
*/
#ifndef FIRING_SIM_H
#define FIRING_SIM_H

#include <stdio.h>
#include <math.h>
#include <vector>
#include <PID_v1.h>
#include "../../src/kiln/kiln_program.h"
#include "../../src/kiln/kiln_safety.h"
#include "kiln_model.h"

extern unsigned long g_sim_ms;   // the simulation clock behind millis() (test_firing.cpp)

struct SimConfig {
  // controller - firmware defaults (PIDKiln_prefs.ino / data/etc/pidkiln.conf, PIDKiln.h)
  double kp = 120, ki = 1.2, kd = 0.6;
  int poe = 0;                      // PID_POE: 0 = proportional on measurement (P_ON_M), 1 = on error
  uint16_t window_ms = 30000;       // PID_Window
  uint16_t min_pulse_ms = 1000;     // RELAY_MIN_PULSE_MS
  int16_t threshold = -1;           // PID_Temp_Threshold (-1 = off)
  uint16_t runaway_min = 20;        // Thermal_Runaway
  uint16_t max_temp = 1260;         // MAX_Temperature
  uint8_t min_temp = 10;            // MIN_Temperature
  double underfire_tol = 15;        // UNDERFIRE_TOLERANCE_C
  // kiln and faults
  KilnModelParams kiln;
  double power_factor = 1.0;        // element wear: fraction of rated power
  double element_fail_at_s = -1;    // from this time on, power is element_fail_factor of rated
  double element_fail_factor = 0;
  double tc_out_at_s = -1;          // from this time on, the thermocouple reads the room (fell out of the kiln)
  double max_hours = 30;
  const char *csv_path = nullptr;   // optional trace, one row per minute
};

struct SimResult {
  PROGRAM_RUN_STATE state = PR_READY;
  uint8_t error = 0;                // abort error, or PR_ERR_TARGET_NOT_REACHED (program ENDED, alarm latched)
  bool alarm = false;               // alarm latched at the end
  double end_s = 0;                 // program end or abort
  double peak_chamber = 0;          // true kiln temperature
  double peak_measured = 0;         // kiln_temp as the controller saw it
  double max_over_set = 0;          // max (true chamber - set point) while active
  double max_behind_set = 0;        // max (set point - measured) while active
  double chamber_at_end = 0;
  double final_dwell_min = 1e9, final_dwell_max = -1e9;   // true chamber temp during the last step's dwell
  double threshold_s = 0;           // time held in PR_THRESHOLD
  double energy_kwh = 0;
  uint32_t contactor_closes = 0;
  double min_close_interval_s = 1e9;
  double min_on_s = 1e9, min_off_s = 1e9;
  double heat_after_end_s = 0;      // time the heater was ON after the program ended/aborted (must be 0)
};

inline SimResult run_firing(const std::vector<PROGRAM> &prog, const SimConfig &cfg){
  SimResult r;
  KilnModel kiln(cfg.kiln);
  FILE *csv = cfg.csv_path ? fopen(cfg.csv_path, "w") : nullptr;
  if(csv) fprintf(csv, "t_h,chamber_c,measured_c,set_c,pid_on_ms,state,step\n");

  // firmware globals
  double kiln_temp = 0, set_temp = 0, pid_out = 0, peak_temp = 0;
  float temp_incr = 0;
  int step = -1;
  PROGRAM_RUN_STATE state = PR_READY;
  StepSequencer steps;
  RelayWindow window;
  RunawayDetector runaway;

  g_sim_ms = 0;
  PID pid(&kiln_temp, &pid_out, &set_temp, 0, 0, 0, P_ON_E, DIRECT);   // as declared in PIDKiln.h

  const uint32_t dt_ms = 100;      // PID sample time; the firmware loop runs every 10 ms but computes the PID every 100 ms
  const double dt = dt_ms/1000.0;
  bool seeded = false, heater = false;
  uint16_t cnt1 = 0;
  double last_close_s = -1e9, last_edge_s = 0;

  auto now_s = [&]{ return g_sim_ms/1000.0; };
  auto mono = [&]{ return (int64_t)(g_sim_ms/1000); };
  auto abort_prog = [&](uint8_t err){ r.error = err; r.alarm = true; state = PR_ABORTED; r.end_s = now_s(); };

  for(uint64_t i = 0; now_s() < cfg.max_hours*3600.0; i++){
    bool active = program_is_active(state);

    // --- 1 Hz block (timer semaphore) ---
    if(i % (1000/dt_ms) == 0){
      if(!seeded){ kiln_temp = kiln.tc_c; seeded = true; }
      else kiln_temp = filter_kiln_temp(kiln_temp, kiln.tc_c);

      if(cnt1 > 9) cnt1 = 0; else cnt1++;

      if(i == 0){   // START_Program (after the first reading, as on the device)
        runaway.reset();
        peak_temp = kiln_temp;
        pid.SetTunings(cfg.kp, cfg.ki, cfg.kd, cfg.poe);
        steps.start(mono(), step);
        steps.tick(mono(), prog.data(), prog.size(), kiln_temp, cfg.threshold, state, step, set_temp, temp_incr);
        window.begin(g_sim_ms);
        pid.SetOutputLimits(0, cfg.window_ms);
        pid.SetMode(AUTOMATIC);
        state = PR_RUNNING;
        active = true;
      }else if(active){
        if(kiln_temp > peak_temp) peak_temp = kiln_temp;
        STEP_ACTION a = steps.tick(mono(), prog.data(), prog.size(), kiln_temp, cfg.threshold, state, step, set_temp, temp_incr);
        if(a == STEP_END){
          state = PR_ENDED; r.end_s = now_s();
          if(target_not_reached(peak_temp, prog.data(), prog.size(), cfg.underfire_tol)){ r.error = PR_ERR_TARGET_NOT_REACHED; r.alarm = true; }
        }
        else if(cnt1 == 6){   // SAFETY_Check
          if(runaway.update(g_sim_ms, set_temp, kiln_temp, cfg.runaway_min)) abort_prog(PR_ERR_THERMAL_RUNAWAY);
          else{
            LimitResult lim = check_limits(kiln_temp, 20, cfg.min_temp, cfg.max_temp, 1000);
            if(lim.too_cold) abort_prog(PR_ERR_TOO_COLD);
            else if(lim.too_hot) abort_prog(PR_ERR_TOO_HOT);
          }
        }else if(cnt1 == 9) cnt1 = 0;
      }
      active = program_is_active(state);
      if(!active && r.chamber_at_end == 0 && r.end_s > 0) r.chamber_at_end = kiln.chamber_c;
    }

    // --- PID and relay window (Program_Loop, every iteration) ---
    bool on = false;
    if(active){
      pid.Compute();
      on = window.update(g_sim_ms, cfg.window_ms, pid_out, cfg.min_pulse_ms);
    }
    if(on != heater){
      double t = now_s(), held = t - last_edge_s;
      if(heater){ if(held < r.min_on_s) r.min_on_s = held; }
      else if(i > 0){ if(held < r.min_off_s) r.min_off_s = held; }
      if(on){
        r.contactor_closes++;
        if(t - last_close_s < r.min_close_interval_s) r.min_close_interval_s = t - last_close_s;
        last_close_s = t;
      }
      last_edge_s = t;
      heater = on;
    }
    if(heater && !active) r.heat_after_end_s += dt;

    // --- kiln ---
    double factor = cfg.power_factor;
    if(cfg.element_fail_at_s >= 0 && now_s() >= cfg.element_fail_at_s) factor *= cfg.element_fail_factor;
    double power = heater ? cfg.kiln.element_w*factor : 0;
    bool tc_in = !(cfg.tc_out_at_s >= 0 && now_s() >= cfg.tc_out_at_s);
    kiln.step(dt, power, tc_in);
    r.energy_kwh += power*dt/3.6e6;

    // --- metrics ---
    if(active){
      if(kiln.chamber_c > r.peak_chamber) r.peak_chamber = kiln.chamber_c;
      if(kiln_temp > r.peak_measured) r.peak_measured = kiln_temp;
      if(kiln.chamber_c - set_temp > r.max_over_set) r.max_over_set = kiln.chamber_c - set_temp;
      if(set_temp - kiln_temp > r.max_behind_set) r.max_behind_set = set_temp - kiln_temp;
      if(state == PR_THRESHOLD) r.threshold_s += dt;
      if(step == (int)prog.size()-1 && !steps.is_it_dwell){   // dwell of the last step
        if(kiln.chamber_c < r.final_dwell_min) r.final_dwell_min = kiln.chamber_c;
        if(kiln.chamber_c > r.final_dwell_max) r.final_dwell_max = kiln.chamber_c;
      }
    }
    if(csv && i % (60000/dt_ms) == 0)
      fprintf(csv, "%.3f,%.1f,%.1f,%.1f,%.0f,%d,%d\n", now_s()/3600, kiln.chamber_c, kiln_temp, set_temp, pid_out, (int)state, step);

    g_sim_ms += dt_ms;
    if(!active && r.end_s > 0 && now_s() > r.end_s + 60) break;   // a minute after the end: outputs must have stayed off
  }
  r.state = state;
  if(csv) fclose(csv);
  return r;
}

inline void print_result(const char *name, const SimResult &r){
  printf("[SIM] %-34s state=%d err=%2d end=%5.2fh peak=%6.1fC measured_peak=%6.1fC over_set=%5.1fC behind_set=%6.1fC "
         "last_dwell=%6.1f..%6.1fC threshold=%4.2fh closes=%4u min_close_gap=%4.0fs min_on=%4.1fs min_off=%4.1fs energy=%5.1fkWh\n",
         name, (int)r.state, r.error, r.end_s/3600, r.peak_chamber, r.peak_measured, r.max_over_set, r.max_behind_set,
         r.final_dwell_min > 1e8 ? 0 : r.final_dwell_min, r.final_dwell_max < -1e8 ? 0 : r.final_dwell_max,
         r.threshold_s/3600, (unsigned)r.contactor_closes, r.min_close_interval_s > 1e8 ? 0 : r.min_close_interval_s,
         r.min_on_s > 1e8 ? 0 : r.min_on_s, r.min_off_s > 1e8 ? 0 : r.min_off_s, r.energy_kwh);
}

#endif
