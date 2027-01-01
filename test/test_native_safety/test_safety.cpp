/*
** Host-side unit tests for the plain C++ safety core (src/kiln).   pio test -e native
**
** These pin down current behaviour (characterisation tests) so that refactors and the planned safety work
** can't change it by accident. Tests marked "KNOWN BUG" document behaviour that a follow-up PR will fix -
** when fixing, change the expectation in the same commit as the code. "was:" notes record fixed bugs.
*/
#include <string.h>
#include <unity.h>
#include "../../src/kiln/kiln_types.h"
#include "../../src/kiln/kiln_safety.h"
#include "../../src/kiln/kiln_config.h"
#include "../../src/kiln/kiln_control.h"
#include "../../src/kiln/kiln_program.h"

void setUp(){}
void tearDown(){}

static const uint32_t MIN_MS = 60000UL;

/*
** Program states
*/
void test_active_states_are_running_paused_threshold(){
  for(int s=PR_NONE; s<PR_end; s++){
    bool expected = (s==PR_RUNNING || s==PR_PAUSED || s==PR_THRESHOLD);
    TEST_ASSERT_EQUAL_MESSAGE(expected, program_is_active((PROGRAM_RUN_STATE)s), "state");
  }
}

/*
** Alarm latch and start permission
*/
void test_alarm_trip_latches_until_acknowledged(){
  AlarmLatch a;
  TEST_ASSERT_FALSE(a.latched);
  a.trip(PR_ERR_TOO_HOT);
  TEST_ASSERT_TRUE(a.latched);
  TEST_ASSERT_EQUAL_UINT8(PR_ERR_TOO_HOT, a.reason);
  a.acknowledge();
  TEST_ASSERT_FALSE(a.latched);
}

void test_alarm_keeps_first_reason(){
  AlarmLatch a;
  a.trip(PR_ERR_THERMAL_RUNAWAY);
  a.trip(PR_ERR_USER_ABORT);
  TEST_ASSERT_EQUAL_UINT8(PR_ERR_THERMAL_RUNAWAY, a.reason);   // root cause, not the last thing that happened
}

void test_alarm_retrips_after_ack(){
  AlarmLatch a;
  a.trip(PR_ERR_TOO_COLD); a.acknowledge();
  a.trip(PR_ERR_MAX31A_NC);
  TEST_ASSERT_TRUE(a.latched);
  TEST_ASSERT_EQUAL_UINT8(PR_ERR_MAX31A_NC, a.reason);
}

void test_alarm_ack_without_alarm_is_harmless(){
  AlarmLatch a;
  a.acknowledge();
  TEST_ASSERT_FALSE(a.latched);
}

void test_start_allowed_only_from_idle_states_without_alarm(){
  for(int s=PR_NONE; s<PR_end; s++){
    bool idle_with_program = (s==PR_READY || s==PR_ENDED || s==PR_ABORTED);
    TEST_ASSERT_EQUAL_MESSAGE(idle_with_program, start_allowed((PROGRAM_RUN_STATE)s, false), "no alarm");
    TEST_ASSERT_FALSE_MESSAGE(start_allowed((PROGRAM_RUN_STATE)s, true), "alarm latched");
  }
}

/*
** Thermal runaway
*/
void test_runaway_disabled_never_trips(){
  RunawayDetector r;
  for(uint32_t t=1000; t<10*60*MIN_MS; t+=MIN_MS)
    TEST_ASSERT_FALSE(r.update(t, 1000, 20, 0));
  TEST_ASSERT_EQUAL_UINT32(0, r.start_ms);
}

void test_runaway_not_heating_never_trips(){
  RunawayDetector r;
  // set only 4.9C above kiln - below RUNAWAY_MIN_DELTA, so not "asking for heat"
  for(uint32_t t=1000; t<5*60*MIN_MS; t+=MIN_MS)
    TEST_ASSERT_FALSE(r.update(t, 104.9, 100, 20));
}

void test_runaway_trips_after_window_without_rise(){
  RunawayDetector r;
  const uint32_t t0=5000;
  TEST_ASSERT_FALSE(r.update(t0, 200, 100, 20));                 // arms the window
  TEST_ASSERT_FALSE(r.update(t0+20*MIN_MS, 200, 104.9, 20));     // exactly at the window - not yet (strict >)
  TEST_ASSERT_TRUE (r.update(t0+20*MIN_MS+1, 200, 104.9, 20));   // 4.9C rise is not enough
}

void test_runaway_delta_of_exactly_5C_counts_as_heating(){
  RunawayDetector r;
  TEST_ASSERT_FALSE(r.update(1000, 105, 100, 1));
  TEST_ASSERT_TRUE (r.update(1000+MIN_MS+1, 105, 100, 1));
}

void test_runaway_progress_restarts_window(){
  RunawayDetector r;
  const uint32_t t0=5000;
  r.update(t0, 500, 100, 20);
  TEST_ASSERT_FALSE(r.update(t0+20*MIN_MS-1, 500, 105, 20));     // +5C just in time - window restarts here
  TEST_ASSERT_EQUAL_UINT32(t0+20*MIN_MS-1, r.start_ms);
  TEST_ASSERT_EQUAL_DOUBLE(105, r.base_temp);
  TEST_ASSERT_FALSE(r.update(t0+39*MIN_MS, 500, 109, 20));       // second window still running
  TEST_ASSERT_TRUE (r.update(t0+40*MIN_MS, 500, 109, 20));       // no further 5C - trips
}

void test_runaway_leaving_heating_resets_window(){
  RunawayDetector r;
  r.update(1000, 200, 100, 1);
  TEST_ASSERT_FALSE(r.update(1000+MIN_MS/2, 102, 100, 1));       // setpoint reached (dwell / cooling)
  TEST_ASSERT_EQUAL_UINT32(0, r.start_ms);
  TEST_ASSERT_FALSE(r.update(1000+MIN_MS, 200, 100, 1));         // re-armed from here
  TEST_ASSERT_FALSE(r.update(1000+2*MIN_MS, 200, 100, 1));
  TEST_ASSERT_TRUE (r.update(1000+2*MIN_MS+1, 200, 100, 1));
}

void test_runaway_stays_tripped_until_reset(){
  RunawayDetector r;
  r.update(1000, 200, 100, 1);
  TEST_ASSERT_TRUE(r.update(1000+MIN_MS+1, 200, 100, 1));
  TEST_ASSERT_TRUE(r.update(1000+MIN_MS+2, 200, 100, 1));        // caller aborts; detector doesn't silently re-arm
  r.reset();
  TEST_ASSERT_FALSE(r.update(1000+MIN_MS+3, 200, 100, 1));
}

void test_runaway_survives_millis_wrap(){
  RunawayDetector r;
  const uint32_t t0=0xFFFFFFFFUL - MIN_MS/2;                     // ~49.7 days uptime
  r.update(t0, 200, 100, 1);
  TEST_ASSERT_FALSE(r.update(t0+MIN_MS, 200, 100, 1));           // wraps past 0, still within the window
  TEST_ASSERT_TRUE (r.update(t0+MIN_MS+1, 200, 100, 1));
}

void test_runaway_quirk_cannot_arm_at_millis_zero(){
  // start_ms==0 means "not running", so arming at exactly t=0 is deferred to the next call. Harmless
  // (millis() is 0 only right at boot, before any program can start), documented here.
  RunawayDetector r;
  r.update(0, 200, 100, 1);
  TEST_ASSERT_EQUAL_UINT32(0, r.start_ms);
  r.update(1, 200, 100, 1);
  TEST_ASSERT_EQUAL_UINT32(1, r.start_ms);
}

/*
** Temperature limits
*/
void test_limits_normal(){
  LimitResult l=check_limits(800, 40, 0, 1260, 130);
  TEST_ASSERT_FALSE(l.too_cold);
  TEST_ASSERT_FALSE(l.too_hot);
  TEST_ASSERT_FALSE(l.housing_too_hot);
}

void test_limits_boundaries_are_strict(){
  LimitResult l=check_limits(1260, 130, 10, 1260, 130);
  TEST_ASSERT_FALSE(l.too_hot);
  TEST_ASSERT_FALSE(l.housing_too_hot);
  l=check_limits(10, 0, 10, 1260, 130);
  TEST_ASSERT_FALSE(l.too_cold);
}

void test_limits_too_hot(){
  LimitResult l=check_limits(1260.1, 40, 0, 1260, 130);
  TEST_ASSERT_TRUE(l.too_hot);
  TEST_ASSERT_FALSE(l.too_cold);
}

void test_limits_too_cold(){
  LimitResult l=check_limits(4.9, 40, 5, 1260, 130);
  TEST_ASSERT_TRUE(l.too_cold);
  TEST_ASSERT_FALSE(l.too_hot);
}

void test_limits_cold_wins_over_hot_on_inverted_config(){
  LimitResult l=check_limits(50, 40, 100, 10, 130);              // min > max: misconfigured
  TEST_ASSERT_TRUE(l.too_cold);
  TEST_ASSERT_FALSE(l.too_hot);
}

void test_limits_housing_independent_of_kiln(){
  LimitResult l=check_limits(1300, 131, 0, 1260, 130);
  TEST_ASSERT_TRUE(l.too_hot);
  TEST_ASSERT_TRUE(l.housing_too_hot);
  l=check_limits(-5, 131, 0, 1260, 130);
  TEST_ASSERT_TRUE(l.too_cold);
  TEST_ASSERT_TRUE(l.housing_too_hot);
}

/*
** Thermocouple error grace
*/
void test_grace_zero_aborts_on_first_error(){
  uint8_t e=0;
  TEST_ASSERT_TRUE(grace_on_error(e, 0));
  TEST_ASSERT_EQUAL_UINT8(0, e);
}

void test_grace_tolerates_n_consecutive_errors(){
  uint8_t e=0;
  for(int i=0;i<3;i++) TEST_ASSERT_FALSE(grace_on_error(e, 3));
  TEST_ASSERT_EQUAL_UINT8(3, e);
  TEST_ASSERT_TRUE(grace_on_error(e, 3));
}

void test_grace_good_reading_decrements_to_zero(){
  uint8_t e=2;
  grace_on_ok(e); TEST_ASSERT_EQUAL_UINT8(1, e);
  grace_on_ok(e); TEST_ASSERT_EQUAL_UINT8(0, e);
  grace_on_ok(e); TEST_ASSERT_EQUAL_UINT8(0, e);
}

void test_grace_alternating_errors_never_abort(){
  uint8_t e=0;
  for(int i=0;i<1000;i++){
    TEST_ASSERT_FALSE(grace_on_error(e, 1));
    grace_on_ok(e);
  }
}

void test_grace_one_error_per_two_good_reads_still_aborts_if_burst(){
  uint8_t e=0;
  TEST_ASSERT_FALSE(grace_on_error(e, 2));
  TEST_ASSERT_FALSE(grace_on_error(e, 2));
  grace_on_ok(e);                                                // one good reading only recovers one
  TEST_ASSERT_FALSE(grace_on_error(e, 2));
  TEST_ASSERT_TRUE (grace_on_error(e, 2));
}

/*
** Relay window (time-proportioned output) with per-window latch and minimum contactor pulse
*/
static const uint16_t W=30000, M=1000;

void test_on_time_clamping(){
  TEST_ASSERT_EQUAL_UINT32(0,     relay_on_time(0,     W, M));
  TEST_ASSERT_EQUAL_UINT32(0,     relay_on_time(999,   W, M));   // too short for a contactor -> off all window
  TEST_ASSERT_EQUAL_UINT32(1000,  relay_on_time(1000,  W, M));
  TEST_ASSERT_EQUAL_UINT32(15000, relay_on_time(15000, W, M));
  TEST_ASSERT_EQUAL_UINT32(29000, relay_on_time(29000, W, M));   // 1000 ms OFF gap is still allowed
  TEST_ASSERT_EQUAL_UINT32(W+1,   relay_on_time(29001, W, M));   // OFF gap too short -> on all window
  TEST_ASSERT_EQUAL_UINT32(W+1,   relay_on_time(W,     W, M));
  TEST_ASSERT_EQUAL_UINT32(W+1,   relay_on_time(99999, W, M));
}

void test_on_time_invalid_pid_output_is_off(){
  TEST_ASSERT_EQUAL_UINT32(0, relay_on_time(-5, W, M));
  TEST_ASSERT_EQUAL_UINT32(0, relay_on_time(0.0/0.0, W, M));     // NaN (e.g. NaN setpoint) -> off
}

void test_on_time_without_min_pulse(){
  TEST_ASSERT_EQUAL_UINT32(0,   relay_on_time(0, W, 0));
  TEST_ASSERT_EQUAL_UINT32(1,   relay_on_time(1, W, 0));
  TEST_ASSERT_EQUAL_UINT32(W+1, relay_on_time(W, W, 0));
}

void test_window_zero_output_is_always_off(){
  RelayWindow r; r.begin(1000);
  for(uint32_t t=1000; t<1000+3*W; t+=250)
    TEST_ASSERT_FALSE(r.update(t, W, 0, M));
}

void test_window_below_min_pulse_never_switches(){
  RelayWindow r; r.begin(0);
  for(uint32_t t=0; t<5*W; t+=100)
    TEST_ASSERT_FALSE(r.update(t, W, 500, M));
}

void test_window_half_duty(){
  RelayWindow r; r.begin(1000);
  TEST_ASSERT_TRUE (r.update(1000,       W, 15000, M));
  TEST_ASSERT_TRUE (r.update(1000+14999, W, 15000, M));
  TEST_ASSERT_FALSE(r.update(1000+15000, W, 15000, M));
  TEST_ASSERT_FALSE(r.update(1000+W,     W, 15000, M));
  TEST_ASSERT_TRUE (r.update(1000+W+1,   W, 15000, M));          // next window
  TEST_ASSERT_EQUAL_UINT32(1000+W, r.start_ms);
}

void test_window_on_time_latched_for_whole_window(){
  // PID output moves every 100 ms; the contactor must not follow it inside a window
  RelayWindow r; r.begin(0);
  TEST_ASSERT_TRUE (r.update(0,     W, 10000, M));
  TEST_ASSERT_TRUE (r.update(5000,  W, 0,     M));               // output dropped - still ON (latched)
  TEST_ASSERT_FALSE(r.update(10000, W, W,     M));               // output jumped - stays OFF (no 2nd pulse)
  TEST_ASSERT_FALSE(r.update(W,     W, W,     M));
  TEST_ASSERT_TRUE (r.update(W+1,   W, W,     M));               // new window picks up the new output
}

void test_window_full_duty_has_no_gap_at_boundaries(){
  RelayWindow r; r.begin(0);
  for(uint32_t t=0; t<=3*W+5; t++)
    TEST_ASSERT_TRUE(r.update(t, W, W, M));
}

void test_window_noisy_pid_at_most_one_pulse_per_window_and_min_lengths(){
  // Pseudo-random PID output every 10 ms (loop rate). Check: <=1 rising edge per window, every ON and every
  // OFF run (except the first/last partial ones) lasts >= M.
  RelayWindow r; r.begin(0);
  uint32_t seed=12345;
  bool prev=false; uint32_t run_start=0; int edges_in_window=0; uint32_t win=0; int runs=0;
  for(uint32_t t=0; t<20*W; t+=10){
    seed=seed*1103515245u+12345u;
    double pid=(double)((seed>>8)%(W+4000)) - 2000.0;            // -2000 .. W+2000
    bool on=r.update(t, W, pid, M);
    if(r.start_ms!=win){ win=r.start_ms; edges_in_window=0; }
    if(on!=prev){
      if(runs>0) TEST_ASSERT_GREATER_OR_EQUAL_UINT32(M, t-run_start);
      runs++;
      run_start=t;
      if(on) TEST_ASSERT_LESS_OR_EQUAL_INT(1, ++edges_in_window);
      prev=on;
    }
  }
  TEST_ASSERT_GREATER_THAN_INT(10, runs);                         // the test actually exercised switching
}

void test_window_first_window_latched_at_first_update(){
  RelayWindow r; r.begin(0);
  TEST_ASSERT_FALSE(r.update(0,    W, 0, M));
  TEST_ASSERT_FALSE(r.update(1000, W, W, M));
}

void test_window_after_stall_catches_up_one_window_per_call(){
  // Control loop stalled for >2 windows (the task watchdog resets at 10 s, so this is defensive):
  // the window advances one step per call, re-latching each time.
  RelayWindow r; r.begin(0);
  r.update(0, W, 19000, M);
  const uint32_t t=2*W+5000;
  TEST_ASSERT_FALSE(r.update(t, W, 19000, M));                    // window 2 of 3 - elapsed 35000
  TEST_ASSERT_EQUAL_UINT32(W, r.start_ms);
  TEST_ASSERT_TRUE (r.update(t, W, 19000, M));                    // caught up: 5000 ms into the window
  TEST_ASSERT_EQUAL_UINT32(2*W, r.start_ms);
}

void test_window_survives_millis_wrap(){
  const uint32_t t0=0xFFFFFFFFUL-5000;
  RelayWindow r; r.begin(t0);
  TEST_ASSERT_TRUE (r.update(t0+4000,  W, 15000, M));
  TEST_ASSERT_TRUE (r.update(t0+14999, W, 15000, M));             // past the wrap
  TEST_ASSERT_FALSE(r.update(t0+15000, W, 15000, M));
}

void test_window_max_uint16_window(){
  RelayWindow r; r.begin(0);
  TEST_ASSERT_TRUE (r.update(60000, 65535, 65535, M));
  RelayWindow r2; r2.begin(0);
  TEST_ASSERT_FALSE(r2.update(60000, 65535, 30000, M));
}

/*
** Heartbeat for the external hardware watchdog
*/
static const uint16_t HB=50;

void test_heartbeat_low_when_inactive(){
  Heartbeat h;
  for(uint32_t t=0; t<5000; t+=10) TEST_ASSERT_FALSE(h.update(t, false, HB));
}

void test_heartbeat_starts_high_and_toggles_every_half_period(){
  Heartbeat h;
  TEST_ASSERT_TRUE (h.update(1000, true, HB));     // rising edge right away
  TEST_ASSERT_TRUE (h.update(1049, true, HB));
  TEST_ASSERT_FALSE(h.update(1050, true, HB));
  TEST_ASSERT_FALSE(h.update(1099, true, HB));
  TEST_ASSERT_TRUE (h.update(1100, true, HB));
}

void test_heartbeat_10hz_at_loop_rate(){
  Heartbeat h; bool prev=false; int edges=0;
  for(uint32_t t=0; t<10000; t+=10){ bool l=h.update(t, true, HB); if(l!=prev) edges++; prev=l; }
  TEST_ASSERT_INT_WITHIN(1, 200, edges);           // 10 s * 10 Hz * 2 edges
}

void test_heartbeat_stops_low_immediately_on_end_or_abort(){
  Heartbeat h;
  h.update(0, true, HB);
  TEST_ASSERT_TRUE (h.update(10, true, HB));
  TEST_ASSERT_FALSE(h.update(20, false, HB));      // program not active any more -> LOW, no more edges
  for(uint32_t t=30; t<2000; t+=10) TEST_ASSERT_FALSE(h.update(t, false, HB));
}

void test_heartbeat_restart_after_reactivation(){
  Heartbeat h;
  h.update(0, true, HB); h.update(60, true, HB);
  h.update(70, false, HB);
  TEST_ASSERT_TRUE(h.update(80, true, HB));
  TEST_ASSERT_TRUE(h.update(129, true, HB));
  TEST_ASSERT_FALSE(h.update(130, true, HB));
}

void test_heartbeat_records_max_loop_gap(){
  Heartbeat h;
  h.update(0, true, HB);
  for(uint32_t t=10; t<=1000; t+=10) h.update(t, true, HB);
  h.update(1750, true, HB);                        // e.g. a SPIFFS log write stalled the loop 750 ms
  h.update(1760, true, HB);
  TEST_ASSERT_EQUAL_UINT32(750, h.max_gap_ms);
  h.update(1770, false, HB);
  TEST_ASSERT_EQUAL_UINT32(750, h.max_gap_ms);     // kept after the program ends (logged at END)
  h.update(5000, true, HB);
  TEST_ASSERT_EQUAL_UINT32(0, h.max_gap_ms);       // reset for the next firing
}

void test_heartbeat_survives_millis_wrap(){
  Heartbeat h; const uint32_t t0=0xFFFFFFFFUL-20;
  TEST_ASSERT_TRUE (h.update(t0, true, HB));
  TEST_ASSERT_TRUE (h.update(t0+49, true, HB));
  TEST_ASSERT_FALSE(h.update(t0+50, true, HB));
}

/*
** Current transformer (CT): RMS and welded-contactor / low-current checks
*/
#include <math.h>
static double sine_rms(double amp, double dc, double hz, double ms, double fs_hz){
  RmsAccumulator r;
  for(double t=0; t<ms/1000.0; t+=1.0/fs_hz) r.add(dc + amp*sin(2*M_PI*hz*t));
  return r.rms();
}

void test_rms_of_sine_removes_dc_bias(){
  // 2 full 60 Hz cycles, ADC bias at 1650 mV, 1000 mV peak -> 707 mV RMS
  TEST_ASSERT_DOUBLE_WITHIN(5, 707.1, sine_rms(1000, 1650, 60, 1000.0*2/60, 30000));
  TEST_ASSERT_DOUBLE_WITHIN(5, 707.1, sine_rms(1000, 0,    50, 40, 30000));       // 2 cycles at 50 Hz
}

void test_rms_of_flat_signal_is_zero(){
  RmsAccumulator r;
  for(int i=0;i<1000;i++) r.add(1650);
  TEST_ASSERT_DOUBLE_WITHIN(0.001, 0, r.rms());
}

void test_rms_empty_is_zero_and_reset_works(){
  RmsAccumulator r;
  TEST_ASSERT_EQUAL_DOUBLE(0, r.rms());
  r.add(1); r.add(-1);
  TEST_ASSERT_DOUBLE_WITHIN(1e-9, 1, r.rms());
  r.reset();
  TEST_ASSERT_EQUAL_DOUBLE(0, r.rms());
}

static const double T_OFF_MAX=2.0, T_ON_MIN=22.0;
static const uint32_t T_SETTLE=500;
static const uint8_t T_CONFIRM=3;

void test_ct_normal_operation_is_ok(){
  CurrentCheck c;
  for(int i=0;i<20;i++){
    TEST_ASSERT_EQUAL_UINT8(CT_OK, c.update(28.0, true,  5000, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM));
    TEST_ASSERT_EQUAL_UINT8(CT_OK, c.update(0.3,  false, 5000, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM));
  }
}

void test_ct_current_when_off_needs_confirmation(){
  CurrentCheck c;
  TEST_ASSERT_EQUAL_UINT8(CT_OK, c.update(27, false, 5000, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM));
  TEST_ASSERT_EQUAL_UINT8(CT_OK, c.update(27, false, 5500, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM));
  TEST_ASSERT_EQUAL_UINT8(CT_CURRENT_WHEN_OFF, c.update(27, false, 6000, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM));
  TEST_ASSERT_EQUAL_UINT8(CT_CURRENT_WHEN_OFF, c.update(27, false, 6500, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM));  // keeps reporting
}

void test_ct_single_off_spike_is_ignored(){
  CurrentCheck c;
  c.update(27, false, 5000, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM);
  c.update(27, false, 5500, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM);
  TEST_ASSERT_EQUAL_UINT8(CT_OK, c.update(0.2, false, 6000, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM));   // resets the count
  TEST_ASSERT_EQUAL_UINT8(CT_OK, c.update(27,  false, 6500, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM));
}

void test_ct_ignores_readings_right_after_a_switch(){
  // contactor drop-out time + the measurement window: readings < settle after a command change don't count
  CurrentCheck c;
  for(int i=0;i<10;i++) TEST_ASSERT_EQUAL_UINT8(CT_OK, c.update(27, false, 100, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM));
  for(int i=0;i<10;i++) TEST_ASSERT_EQUAL_UINT8(CT_OK, c.update(0,  true,  100, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM));
}

void test_ct_welded_contactor_detected_across_short_off_periods(){
  // Welded control contactor during a firing: only ~1 settled reading per OFF period, ON readings in between
  // must not reset the OFF evidence.
  CurrentCheck c; uint8_t r=CT_OK;
  for(int w=0; w<3 && r==CT_OK; w++){
    c.update(28, true,  2000, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM);
    r=c.update(28, false, 700, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM);
  }
  TEST_ASSERT_EQUAL_UINT8(CT_CURRENT_WHEN_OFF, r);
}

void test_ct_off_threshold_is_strict(){
  CurrentCheck c;
  for(int i=0;i<5;i++) TEST_ASSERT_EQUAL_UINT8(CT_OK, c.update(2.0, false, 5000, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM));
}

void test_ct_low_current_when_on_reported_once_per_episode(){
  CurrentCheck c;
  c.update(18, true, 5000, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM);
  c.update(18, true, 5500, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM);
  TEST_ASSERT_EQUAL_UINT8(CT_LOW_CURRENT_WHEN_ON, c.update(18, true, 6000, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM));
  TEST_ASSERT_EQUAL_UINT8(CT_OK, c.update(18, true, 6500, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM));        // already reported
  TEST_ASSERT_EQUAL_UINT8(CT_OK, c.update(28, true, 7000, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM));        // recovered
  c.update(0, true, 7500, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM);
  c.update(0, true, 8000, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM);
  TEST_ASSERT_EQUAL_UINT8(CT_LOW_CURRENT_WHEN_ON, c.update(0, true, 8500, T_OFF_MAX, T_ON_MIN, T_SETTLE, T_CONFIRM)); // new episode
}

void test_ct_low_current_check_disabled_with_zero_min(){
  CurrentCheck c;
  for(int i=0;i<10;i++) TEST_ASSERT_EQUAL_UINT8(CT_OK, c.update(0, true, 5000, T_OFF_MAX, 0, T_SETTLE, T_CONFIRM));
}

void test_ct_off_check_cannot_be_disabled_by_zero_min(){
  CurrentCheck c; uint8_t r=CT_OK;
  for(int i=0;i<3;i++) r=c.update(27, false, 5000, T_OFF_MAX, 0, T_SETTLE, T_CONFIRM);
  TEST_ASSERT_EQUAL_UINT8(CT_CURRENT_WHEN_OFF, r);
}

/*
** MAX31856 register decoding
*/
// Build a 16-byte register snapshot (0x00..0x0F) as the driver reads it
static void tc_regs(uint8_t r[16], uint8_t cr0, uint8_t cr1, int32_t ltc_raw19, int16_t cj_raw14, uint8_t sr){
  memset(r,0,16);
  r[0]=cr0; r[1]=cr1; r[2]=0xFF; r[3]=0x7F; r[4]=0xC0; r[5]=0x7F; r[6]=0xFF; r[7]=0x80; r[8]=0x00;
  uint16_t cj=(uint16_t)(cj_raw14*4);
  r[10]=cj>>8; r[11]=cj&0xFF;
  uint32_t ltc=(uint32_t)(ltc_raw19*32) & 0xFFFFFF;
  r[12]=ltc>>16; r[13]=(ltc>>8)&0xFF; r[14]=ltc&0xFF;
  r[15]=sr;
}
static const uint8_t CR0_60=MAX31856_CR0_EXPECTED(60), CR1_K=3;

void test_load_refused_while_program_active(){
  // Replacing the in-memory program mid-firing used to set PR_READY with the heater outputs frozen and every
  // firmware check (safety, runaway, aborts) switched off
  TEST_ASSERT_FALSE(load_allowed(PR_RUNNING));
  TEST_ASSERT_FALSE(load_allowed(PR_PAUSED));
  TEST_ASSERT_FALSE(load_allowed(PR_THRESHOLD));
  TEST_ASSERT_TRUE(load_allowed(PR_NONE));
  TEST_ASSERT_TRUE(load_allowed(PR_READY));
  TEST_ASSERT_TRUE(load_allowed(PR_ENDED));
  TEST_ASSERT_TRUE(load_allowed(PR_ABORTED));
}

void test_ramp_setpoint_never_passes_step_target(){
  // Heating ramp: stops at the target even if the step end is late (clock jump, slow loop)
  TEST_ASSERT_DOUBLE_WITHIN(1e-9, 1000.5, ramp_setpoint(1000.0, 0.5, 1186));
  TEST_ASSERT_DOUBLE_WITHIN(1e-9, 1186.0, ramp_setpoint(1185.8, 0.5, 1186));
  TEST_ASSERT_DOUBLE_WITHIN(1e-9, 1186.0, ramp_setpoint(1186.0, 0.5, 1186));
  // Cooling ramp
  TEST_ASSERT_DOUBLE_WITHIN(1e-9, 899.5, ramp_setpoint(900.0, -0.5, 600));
  TEST_ASSERT_DOUBLE_WITHIN(1e-9, 600.0, ramp_setpoint(600.2, -0.5, 600));
  // Dwell (no increment) holds
  TEST_ASSERT_DOUBLE_WITHIN(1e-9, 1186.0, ramp_setpoint(1186.0, 0, 1186));
}

void test_ramp_setpoint_already_past_target_is_pulled_back(){
  // A set point already beyond the target in the ramp direction is clamped to the target, never pushed further
  TEST_ASSERT_DOUBLE_WITHIN(1e-9, 1186.0, ramp_setpoint(1250.0, 0.5, 1186));
  TEST_ASSERT_DOUBLE_WITHIN(1e-9, 600.0, ramp_setpoint(550.0, -0.5, 600));
}

void test_step_deadline_with_monotonic_seconds(){
  // step_elapsed: wrap-safe "has this step ended" on a monotonic seconds counter
  TEST_ASSERT_FALSE(step_ended(1000, 1000+3600, 1000+3599));
  TEST_ASSERT_TRUE(step_ended(1000, 1000+3600, 1000+3601));
  TEST_ASSERT_FALSE(step_ended(1000, 1000+3600, 1000+3600));   // strictly after, like the old time(NULL)>end
  TEST_ASSERT_FALSE(step_ended(1000, 1000+3600, 500));          // a counter going backwards never ends a step early
}

/*
** Config parsing (pidkiln.conf and web prefs)
*/
void test_conf_line_split(){
  char k[40], v[40];
  TEST_ASSERT_TRUE(split_conf_line("MAX_Temperature = 1260", k, sizeof k, v, sizeof v));
  TEST_ASSERT_EQUAL_STRING("MAX_Temperature", k); TEST_ASSERT_EQUAL_STRING("1260", v);
  // no space before '=' used to drop the key's last letter ("MAX_Temperatur") and silently keep the default
  TEST_ASSERT_TRUE(split_conf_line("MAX_Temperature=1100", k, sizeof k, v, sizeof v));
  TEST_ASSERT_EQUAL_STRING("MAX_Temperature", k); TEST_ASSERT_EQUAL_STRING("1100", v);
  TEST_ASSERT_TRUE(split_conf_line("  PID_Kp = 120   # gains x6", k, sizeof k, v, sizeof v));
  TEST_ASSERT_EQUAL_STRING("PID_Kp", k); TEST_ASSERT_EQUAL_STRING("120", v);
  // '#' inside a value (passwords) is kept - only whitespace + '#' starts a comment
  TEST_ASSERT_TRUE(split_conf_line("Auth_Password = ab#cd", k, sizeof k, v, sizeof v));
  TEST_ASSERT_EQUAL_STRING("ab#cd", v);
  TEST_ASSERT_FALSE(split_conf_line("# MAX_Temperature = 1", k, sizeof k, v, sizeof v));
  TEST_ASSERT_FALSE(split_conf_line("", k, sizeof k, v, sizeof v));
  TEST_ASSERT_FALSE(split_conf_line("no equals sign", k, sizeof k, v, sizeof v));
  TEST_ASSERT_FALSE(split_conf_line("= 5", k, sizeof k, v, sizeof v));
  TEST_ASSERT_FALSE(split_conf_line("Key =   ", k, sizeof k, v, sizeof v));
  char small[4];
  TEST_ASSERT_FALSE(split_conf_line("LongKeyName = 1", small, sizeof small, v, sizeof v));   // never truncated silently
}

void test_parse_int_strict(){
  long n;
  TEST_ASSERT_TRUE(parse_int_strict("1260", &n));  TEST_ASSERT_EQUAL(1260, n);
  TEST_ASSERT_TRUE(parse_int_strict("-3600", &n)); TEST_ASSERT_EQUAL(-3600, n);
  TEST_ASSERT_TRUE(parse_int_strict("+5", &n));    TEST_ASSERT_EQUAL(5, n);
  TEST_ASSERT_FALSE(parse_int_strict("twenty", &n));   // toInt() gave 0: silently disabled the runaway check
  TEST_ASSERT_FALSE(parse_int_strict("20min", &n));
  TEST_ASSERT_FALSE(parse_int_strict("", &n));
  TEST_ASSERT_FALSE(parse_int_strict("-", &n));
  TEST_ASSERT_FALSE(parse_int_strict("1.5", &n));
  TEST_ASSERT_FALSE(parse_int_strict("99999999999", &n));
}

void test_parse_float_strict(){
  double d;
  TEST_ASSERT_TRUE(parse_float_strict("1.2", &d));   TEST_ASSERT_DOUBLE_WITHIN(1e-9, 1.2, d);
  TEST_ASSERT_TRUE(parse_float_strict("120", &d));   TEST_ASSERT_DOUBLE_WITHIN(1e-9, 120, d);
  TEST_ASSERT_TRUE(parse_float_strict("-0.5", &d));  TEST_ASSERT_DOUBLE_WITHIN(1e-9, -0.5, d);
  TEST_ASSERT_TRUE(parse_float_strict(".5", &d));    TEST_ASSERT_DOUBLE_WITHIN(1e-9, 0.5, d);
  TEST_ASSERT_FALSE(parse_float_strict("1.2.3", &d));
  TEST_ASSERT_FALSE(parse_float_strict("abc", &d));
  TEST_ASSERT_FALSE(parse_float_strict(".", &d));
  TEST_ASSERT_FALSE(parse_float_strict("", &d));
  TEST_ASSERT_FALSE(parse_float_strict("1e5", &d));
}

void test_parse_date_time(){
  int a,b,c;
  TEST_ASSERT_TRUE(parse_date("2026-12-10", &a,&b,&c)); TEST_ASSERT_EQUAL(2026,a); TEST_ASSERT_EQUAL(12,b); TEST_ASSERT_EQUAL(10,c);
  TEST_ASSERT_TRUE(parse_date("2021.11.18", &a,&b,&c));
  TEST_ASSERT_FALSE(parse_date("2022-05", &a,&b,&c));      // used to crash every boot (atoi(NULL))
  TEST_ASSERT_FALSE(parse_date("2022-13-01", &a,&b,&c));
  TEST_ASSERT_FALSE(parse_date("2022-02-00", &a,&b,&c));
  TEST_ASSERT_FALSE(parse_date("1969-01-01", &a,&b,&c));
  TEST_ASSERT_FALSE(parse_date("2022-01-01x", &a,&b,&c));
  TEST_ASSERT_FALSE(parse_date("a very long string that would overflow a small buffer", &a,&b,&c));
  TEST_ASSERT_TRUE(parse_time("23:59:59", &a,&b,&c)); TEST_ASSERT_EQUAL(23,a); TEST_ASSERT_EQUAL(59,c);
  TEST_ASSERT_FALSE(parse_time("24:00:00", &a,&b,&c));
  TEST_ASSERT_FALSE(parse_time("12:00", &a,&b,&c));
  TEST_ASSERT_FALSE(parse_time("", &a,&b,&c));
}

void test_temp_stale_after_grace_plus_margin(){
  // Reads happen every 1 s; within the grace count the old kiln_temp is kept on purpose. Beyond grace + 3 s
  // without a good reading (dead timer, stuck read path) the firing must stop - the heartbeat can't see this.
  TEST_ASSERT_FALSE(temp_stale(10000, 10000, 0));
  TEST_ASSERT_FALSE(temp_stale(13000, 10000, 0));
  TEST_ASSERT_TRUE(temp_stale(13001, 10000, 0));
  TEST_ASSERT_FALSE(temp_stale(18000, 10000, 5));
  TEST_ASSERT_TRUE(temp_stale(18001, 10000, 5));
  TEST_ASSERT_FALSE(temp_stale(1000, 0xFFFFFC18u, 0));   // millis() wrap: last ok 1 s before the wrap, 2 s ago
  TEST_ASSERT_TRUE(temp_stale(2001, 0xFFFFFC18u, 0));    // 3.001 s ago
}

void test_ct_window_validity(){
  // A measurement window preempted by the control task has a sampling hole: its RMS is wrong, so it's no evidence
  TEST_ASSERT_TRUE(ct_window_ok(800, 200));
  TEST_ASSERT_TRUE(ct_window_ok(100, 1000));
  TEST_ASSERT_FALSE(ct_window_ok(800, 1001));   // > 1 ms gap (6% of a 60 Hz cycle)
  TEST_ASSERT_FALSE(ct_window_ok(99, 100));     // too few samples
  TEST_ASSERT_FALSE(ct_window_ok(0, 0));
}

/*
** Boot: persisted firing flag + persisted alarm latch (NVS) -> which alarm to latch
*/
void test_boot_clean_start_has_no_alarm(){
  TEST_ASSERT_EQUAL_UINT8(0, boot_alarm_reason(false, 0, false));
}

void test_boot_power_loss_mid_firing_latches_alarm(){
  // ESP_RST_POWERON is not "abnormal" - only the persisted firing flag shows a firing was cut short
  TEST_ASSERT_EQUAL_UINT8(PR_ERR_FIRING_INTERRUPTED, boot_alarm_reason(true, 0, false));
}

void test_boot_abnormal_reset_latches_alarm(){
  TEST_ASSERT_EQUAL_UINT8(PR_ERR_ABNORMAL_RESET, boot_alarm_reason(false, 0, true));
  TEST_ASSERT_EQUAL_UINT8(PR_ERR_ABNORMAL_RESET, boot_alarm_reason(true, 0, true));   // more specific than "interrupted"
}

void test_boot_unacknowledged_alarm_survives_power_cycle(){
  // e.g. aborted for a thermocouple fault, then power-cycled before anyone looked: the ORIGINAL reason comes back
  TEST_ASSERT_EQUAL_UINT8(PR_ERR_MAX31A_INT_ERR, boot_alarm_reason(false, PR_ERR_MAX31A_INT_ERR, false));
  TEST_ASSERT_EQUAL_UINT8(PR_ERR_MAX31A_INT_ERR, boot_alarm_reason(true, PR_ERR_MAX31A_INT_ERR, true));
}

/*
** Control commands (web/LCD -> queue -> Program_Loop): which command may run in which state
*/
static const PROGRAM_RUN_STATE ALL_STATES[]={PR_NONE,PR_READY,PR_RUNNING,PR_PAUSED,PR_THRESHOLD,PR_ABORTED,PR_ENDED};

void test_cmd_start_follows_start_allowed(){
  for(auto st: ALL_STATES) for(int al=0; al<2; al++)
    TEST_ASSERT_EQUAL(start_allowed(st,al), command_allowed(CMD_START,st,al));
}

void test_cmd_stops_only_when_active(){
  for(auto st: ALL_STATES){
    TEST_ASSERT_EQUAL(program_is_active(st), command_allowed(CMD_END,st,false));
    TEST_ASSERT_EQUAL(program_is_active(st), command_allowed(CMD_ABORT,st,false));
    TEST_ASSERT_EQUAL(program_is_active(st), command_allowed(CMD_ABORT,st,true));   // a latched alarm never blocks a stop
  }
}

void test_cmd_pause_resume(){
  for(auto st: ALL_STATES){
    TEST_ASSERT_EQUAL(st==PR_RUNNING, command_allowed(CMD_PAUSE,st,false));
    TEST_ASSERT_EQUAL(st==PR_PAUSED,  command_allowed(CMD_RESUME,st,false));
  }
  TEST_ASSERT_FALSE(command_allowed(CMD_RESUME,PR_PAUSED,true));   // resuming = re-heating: not with a latched alarm
}

void test_cmd_load_and_quick_only_when_not_active(){
  for(auto st: ALL_STATES){
    TEST_ASSERT_EQUAL(load_allowed(st), command_allowed(CMD_LOAD,st,false));
    TEST_ASSERT_EQUAL(load_allowed(st), command_allowed(CMD_QUICK,st,false));
  }
}

void test_cmd_ack_and_retune(){
  TEST_ASSERT_TRUE(command_allowed(CMD_ACK_ALARM,PR_ABORTED,true));
  TEST_ASSERT_FALSE(command_allowed(CMD_ACK_ALARM,PR_ABORTED,false));
  for(auto st: ALL_STATES) TEST_ASSERT_EQUAL(program_is_active(st), command_allowed(CMD_RETUNE,st,false));
  TEST_ASSERT_FALSE(command_allowed(CMD_NONE,PR_READY,false));
  TEST_ASSERT_FALSE(command_allowed((CONTROL_CMD)200,PR_RUNNING,false));
}

void test_cmd_stop_classification(){
  // END and ABORT also open the contactors immediately in the requesting task (works even if the loop is hung)
  TEST_ASSERT_TRUE(command_opens_outputs(CMD_END));
  TEST_ASSERT_TRUE(command_opens_outputs(CMD_ABORT));
  TEST_ASSERT_FALSE(command_opens_outputs(CMD_PAUSE));   // PAUSED still holds temperature
  TEST_ASSERT_FALSE(command_opens_outputs(CMD_START));
  TEST_ASSERT_FALSE(command_opens_outputs(CMD_LOAD));
}

/*
** Step sequencer (firmware and host firing simulation share it)
*/
static STEP_ACTION seq_run(StepSequencer &q, int64_t &t, int secs, const PROGRAM *p, uint16_t n, double kiln,
                           PROGRAM_RUN_STATE &st, int &step, double &set, float &incr){
  STEP_ACTION last = STEP_IDLE;
  for(int i=0; i<secs; i++){ STEP_ACTION a = q.tick(++t, p, n, kiln, -1, st, step, set, incr); if(a!=STEP_IDLE) last=a; if(a==STEP_END) break; }
  return last;
}

void test_seq_first_step_ramps_from_kiln_temp(){
  PROGRAM p[] = {{620,10,0}};   // 600 C in 10 min from 20 C = 1 C/s
  StepSequencer q; int step; double set=0; float incr=0; PROGRAM_RUN_STATE st=PR_READY; int64_t t=1000;
  q.start(t, step);
  TEST_ASSERT_EQUAL(STEP_NEW_RAMP, q.tick(t, p, 1, 20, -1, st, step, set, incr));
  TEST_ASSERT_EQUAL_INT(0, step);
  TEST_ASSERT_FLOAT_WITHIN(0.001, 1.0, incr);
  TEST_ASSERT_DOUBLE_WITHIN(0.01, 21, set);       // set point starts at the kiln temperature and ramps each tick
  st=PR_RUNNING;
  seq_run(q, t, 100, p, 1, 20, st, step, set, incr);
  TEST_ASSERT_DOUBLE_WITHIN(0.01, 121, set);
}

void test_seq_pause_holds_set_point_and_step(){
  PROGRAM p[] = {{620,10,0}};
  StepSequencer q; int step; double set=0; float incr=0; PROGRAM_RUN_STATE st=PR_READY; int64_t t=0;
  q.start(t, step); q.tick(t, p, 1, 20, -1, st, step, set, incr); st=PR_RUNNING;
  seq_run(q, t, 60, p, 1, 20, st, step, set, incr);
  double held=set;
  st=PR_PAUSED;
  seq_run(q, t, 3600, p, 1, 20, st, step, set, incr);   // an hour paused: no ramp, no step end
  TEST_ASSERT_EQUAL_DOUBLE(held, set);
  TEST_ASSERT_EQUAL_INT(0, step);
  st=PR_RUNNING;
  TEST_ASSERT_EQUAL(STEP_END, seq_run(q, t, 700, p, 1, 20, st, step, set, incr));   // then the remaining ~9 min
}

void test_seq_zero_ramp_sets_target_at_dwell(){
  PROGRAM p[] = {{100,1,0},{500,0,5}};   // togo 0: no ramp, the dwell sets 500 directly (full-power climb)
  StepSequencer q; int step; double set=0; float incr=0; PROGRAM_RUN_STATE st=PR_READY; int64_t t=0;
  q.start(t, step); q.tick(t, p, 2, 20, -1, st, step, set, incr); st=PR_RUNNING;
  seq_run(q, t, 80, p, 2, 20, st, step, set, incr);
  TEST_ASSERT_EQUAL_INT(1, step);
  TEST_ASSERT_EQUAL_FLOAT(0, incr);
  seq_run(q, t, 20, p, 2, 20, st, step, set, incr);
  TEST_ASSERT_EQUAL_DOUBLE(500, set);
  TEST_ASSERT_EQUAL(STEP_END, seq_run(q, t, 5*60+30, p, 2, 20, st, step, set, incr));
}

/*
** "Target not reached": a program that ran to its end but whose peak kiln temperature stayed below its peak target
*/
void test_peak_target_is_highest_step(){
  PROGRAM p[] = {{120,100,60},{1186,300,10},{1000,60,0}};   // cooling tail after the peak
  TEST_ASSERT_EQUAL_UINT16(1186, program_peak_target(p, 3));
  TEST_ASSERT_EQUAL_UINT16(0, program_peak_target(p, 0));
}

void test_target_not_reached_tolerance(){
  PROGRAM p[] = {{120,100,0},{1186,300,10},{1000,60,0}};
  TEST_ASSERT_FALSE(target_not_reached(1190, p, 3, 15));
  TEST_ASSERT_FALSE(target_not_reached(1171, p, 3, 15));   // exactly at the tolerance: ok
  TEST_ASSERT_TRUE(target_not_reached(1170.9, p, 3, 15));
  TEST_ASSERT_TRUE(target_not_reached(804, p, 3, 15));
  TEST_ASSERT_FALSE(target_not_reached(0, p, 0, 15));       // no program: nothing to judge
}

void test_tc_type_codes(){
  TEST_ASSERT_EQUAL_UINT8(3, tc_type_code('K'));
  TEST_ASSERT_EQUAL_UINT8(3, tc_type_code('k'));
  TEST_ASSERT_EQUAL_UINT8(4, tc_type_code('N'));
  TEST_ASSERT_EQUAL_UINT8(6, tc_type_code('S'));
  TEST_ASSERT_EQUAL_UINT8(0, tc_type_code('B'));
  TEST_ASSERT_EQUAL_UINT8(0xFF, tc_type_code('X'));
  TEST_ASSERT_EQUAL_UINT8(0xFF, tc_type_code(0));
}

void test_tc_cr0_expected(){
  // auto-convert, open-circuit detection (OCFAULT=01), 60 Hz rejection = bit0 clear, 50 Hz = set
  TEST_ASSERT_EQUAL_HEX8(0x90, MAX31856_CR0_EXPECTED(60));
  TEST_ASSERT_EQUAL_HEX8(0x91, MAX31856_CR0_EXPECTED(50));
}

void test_tc_decode_temperatures(){
  uint8_t r[16]; TcReading t;
  tc_regs(r, CR0_60, CR1_K, 128000, 1600, 0);          // 1000.0 C, CJ 25.0 C
  t=decode_max31856(r, CR0_60, CR1_K);
  TEST_ASSERT_EQUAL_UINT8(TC_OK, t.status);
  TEST_ASSERT_DOUBLE_WITHIN(0.001, 1000.0, t.tc_c);
  TEST_ASSERT_DOUBLE_WITHIN(0.001, 25.0, t.cj_c);
  tc_regs(r, CR0_60, CR1_K, -128, -64, 0);             // -1.0 C, CJ -1.0 C (sign extension)
  t=decode_max31856(r, CR0_60, CR1_K);
  TEST_ASSERT_DOUBLE_WITHIN(0.001, -1.0, t.tc_c);
  TEST_ASSERT_DOUBLE_WITHIN(0.001, -1.0, t.cj_c);
  tc_regs(r, CR0_60, CR1_K, 1, 1, 0);                  // resolution: 1/128 C and 1/64 C
  t=decode_max31856(r, CR0_60, CR1_K);
  TEST_ASSERT_DOUBLE_WITHIN(1e-6, 0.0078125, t.tc_c);
  TEST_ASSERT_DOUBLE_WITHIN(1e-6, 0.015625, t.cj_c);
  tc_regs(r, CR0_60, CR1_K, 1260*128, 0, 0);           // full kiln range
  TEST_ASSERT_DOUBLE_WITHIN(0.001, 1260.0, decode_max31856(r, CR0_60, CR1_K).tc_c);
}

void test_tc_fault_bits_are_faults(){
  uint8_t r[16];
  for(int b=0;b<8;b++){
    tc_regs(r, CR0_60, CR1_K, 128000, 1600, (uint8_t)(1<<b));
    TcReading t=decode_max31856(r, CR0_60, CR1_K);
    TEST_ASSERT_EQUAL_UINT8(TC_FAULT, t.status);
    TEST_ASSERT_EQUAL_HEX8(1<<b, t.sr);
  }
}

void test_tc_config_mismatch_means_no_chip(){
  // chip missing (bus reads all 0 or all 1), or chip reset by a glitch (back to defaults: type K, not converting,
  // 60 Hz) - readings would be stale or for the wrong type, so they must not be used
  uint8_t r[16]; TcReading t;
  memset(r,0x00,16); t=decode_max31856(r, CR0_60, CR1_K);
  TEST_ASSERT_EQUAL_UINT8(TC_NO_CHIP, t.status);
  memset(r,0xFF,16); t=decode_max31856(r, CR0_60, CR1_K);
  TEST_ASSERT_EQUAL_UINT8(TC_NO_CHIP, t.status);
  tc_regs(r, 0x00, 0x03, 128000, 1600, 0);             // power-on defaults
  TEST_ASSERT_EQUAL_UINT8(TC_NO_CHIP, decode_max31856(r, CR0_60, CR1_K).status);
  tc_regs(r, CR0_60, 0x03, 128000, 1600, 0);           // configured N, chip says K
  TEST_ASSERT_EQUAL_UINT8(TC_NO_CHIP, decode_max31856(r, CR0_60, 4).status);
  tc_regs(r, MAX31856_CR0_EXPECTED(50), CR1_K, 128000, 1600, 0);
  TEST_ASSERT_EQUAL_UINT8(TC_NO_CHIP, decode_max31856(r, CR0_60, CR1_K).status);
  tc_regs(r, CR0_60, CR1_K, 128000, 1600, 0xFF);       // mismatch wins over fault bits
  TEST_ASSERT_EQUAL_UINT8(TC_NO_CHIP, decode_max31856(r, 0x91, CR1_K).status);
}

void test_tc_fault_clear_bit_is_ignored(){
  uint8_t r[16];
  tc_regs(r, CR0_60|0x02, CR1_K, 128000, 1600, 0);
  TEST_ASSERT_EQUAL_UINT8(TC_OK, decode_max31856(r, CR0_60, CR1_K).status);
}

void test_tc_fault_text(){
  char b[80];
  max31856_fault_text(0x01, b, sizeof(b));
  TEST_ASSERT_EQUAL_STRING("OPEN", b);
  max31856_fault_text(0xC2, b, sizeof(b));
  TEST_ASSERT_EQUAL_STRING("CJ_RANGE TC_RANGE OV/UV", b);
  max31856_fault_text(0, b, sizeof(b));
  TEST_ASSERT_EQUAL_STRING("", b);
  max31856_fault_text(0xFF, b, 8);                    // truncates, stays terminated
  TEST_ASSERT_EQUAL_UINT(7, strlen(b));
}

/*
** Program line parser
*/
static void assert_line(const char *line, uint8_t ret, uint16_t t, uint16_t g, uint16_t d){
  uint16_t out[3]={0xAAAA,0xAAAA,0xAAAA};
  TEST_ASSERT_EQUAL_UINT8_MESSAGE(ret, parse_program_line(line, (uint8_t)strlen(line), 1260, out), line);
  if(ret==0){
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(t, out[0], line);
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(g, out[1], line);
    TEST_ASSERT_EQUAL_UINT16_MESSAGE(d, out[2], line);
  }
}

void test_parse_valid_lines(){
  assert_line("1000:60:30", 0, 1000, 60, 30);
  assert_line("0:0:0",      0, 0, 0, 0);
  assert_line("1260:9999:9999", 0, 1260, 9999, 9999);
  assert_line("05:007:0010",0, 5, 7, 10);
}

void test_parse_temperature_limit(){
  assert_line("1260:1:1", 0, 1260, 1, 1);
  assert_line("1261:1:1", PRG_LINE_TOO_HOT, 0, 0, 0);
}

void test_parse_rejects_bad_characters(){
  assert_line("10a0:60:30", PRG_LINE_BAD_CHAR, 0, 0, 0);
  assert_line("-5:60:30",   PRG_LINE_BAD_CHAR, 0, 0, 0);
  assert_line("1000;60:30", PRG_LINE_BAD_CHAR, 0, 0, 0);   // ';' is just past ':' in ASCII
  assert_line("1000/60:30", PRG_LINE_BAD_CHAR, 0, 0, 0);   // '/' is just before '0'
  assert_line("1000 :60:30",PRG_LINE_BAD_CHAR, 0, 0, 0);
}

void test_parse_rejects_wrong_field_count(){
  assert_line("1000:60",   PRG_LINE_BAD_FORMAT, 0, 0, 0);   // was: temp 0, togo 1000, dwell 60
  assert_line("1000",      PRG_LINE_BAD_FORMAT, 0, 0, 0);
  assert_line("",          PRG_LINE_BAD_FORMAT, 0, 0, 0);
  assert_line("1:2:3:4",   PRG_LINE_BAD_FORMAT, 0, 0, 0);   // was: write outside out[]
  assert_line("1:2:3:4:5:6:7", PRG_LINE_BAD_FORMAT, 0, 0, 0);
  assert_line(":::::::",   PRG_LINE_BAD_FORMAT, 0, 0, 0);
}

void test_parse_rejects_empty_fields(){
  assert_line("1000::30",  PRG_LINE_BAD_FORMAT, 0, 0, 0);
  assert_line(":60:30",    PRG_LINE_BAD_FORMAT, 0, 0, 0);
  assert_line("1000:60:",  PRG_LINE_BAD_FORMAT, 0, 0, 0);
}

void test_parse_rejects_oversized_fields(){
  assert_line("100000:1:1",    PRG_LINE_BAD_FORMAT, 0, 0, 0);   // 6 digits
  assert_line("1:1234567890:1",PRG_LINE_BAD_FORMAT, 0, 0, 0);   // was: int overflow
  assert_line("1:70000:1",     PRG_LINE_BAD_FORMAT, 0, 0, 0);   // > 65535 - was: silently wrapped
  assert_line("1:65535:65535", 0, 1, 65535, 65535);
}

void test_parse_bad_char_reported_before_format(){
  assert_line("1:2:3:a", PRG_LINE_BAD_CHAR, 0, 0, 0);
  assert_line("620.5:180:120", PRG_LINE_BAD_CHAR, 0, 0, 0);     // data/programs/vfail2.txt
}

void test_parse_rejects_embedded_nul(){
  const char line[]={'1','0','0',':','5','\0',':','2'};
  uint16_t out[3];
  TEST_ASSERT_EQUAL_UINT8(PRG_LINE_BAD_CHAR, parse_program_line(line, sizeof(line), 1260, out));
}

void test_parse_output_zeroed_on_failure(){
  uint16_t out[3]={1,2,3};
  TEST_ASSERT_EQUAL_UINT8(PRG_LINE_TOO_HOT, parse_program_line("1361:10:10", 10, 1260, out));
  TEST_ASSERT_EQUAL_UINT16(0, out[0]);
  TEST_ASSERT_EQUAL_UINT16(0, out[1]);
  TEST_ASSERT_EQUAL_UINT16(0, out[2]);
}

void test_parse_max_length_line_does_not_read_past_len(){
  // Exactly 15 chars (the loader's limit), not NUL-terminated: must only read len bytes.
  const char line[15]={'1','2','0','0',':','0','0','0','6','0',':','0','0','3','0'};
  uint16_t out[3];
  TEST_ASSERT_EQUAL_UINT8(0, parse_program_line(line, 15, 1260, out));
  TEST_ASSERT_EQUAL_UINT16(1200, out[0]);
  TEST_ASSERT_EQUAL_UINT16(60,   out[1]);
  TEST_ASSERT_EQUAL_UINT16(30,   out[2]);
}

/*
** Ramp rate (Program_calculate_steps)
*/
void test_ramp_rate_heating_and_cooling(){
  TEST_ASSERT_EQUAL_FLOAT(980.0f/3600, ramp_rate_per_s(20, 1000, 60));
  TEST_ASSERT_EQUAL_FLOAT(-400.0f/1800, ramp_rate_per_s(1000, 600, 30));
  TEST_ASSERT_EQUAL_FLOAT(0.0f, ramp_rate_per_s(500, 500, 10));
}

void test_ramp_rate_matches_original_formula(){
  // Original: (float)(to-from)/(togo*60) - must be bit-identical for togo > 0
  const double from[]={21.37, 95, 600, 1260};
  const uint16_t to[]={95, 1260, 20, 600};
  const uint16_t togo[]={1, 180, 9999, 45};
  for(int i=0;i<4;i++){
    float orig=(float)(to[i]-from[i])/(togo[i]*60);
    TEST_ASSERT_EQUAL_FLOAT(orig, ramp_rate_per_s(from[i], to[i], togo[i]));
  }
}

void test_ramp_rate_zero_minutes_is_finite(){
  // was: division by zero -> set_temp = inf (heater 100%) for ~10 s
  float r=ramp_rate_per_s(20, 1000, 0);
  TEST_ASSERT_FLOAT_IS_DETERMINATE(r);
  TEST_ASSERT_EQUAL_FLOAT(0.0f, r);
  TEST_ASSERT_FLOAT_IS_DETERMINATE(ramp_rate_per_s(1000, 1000, 0));   // was 0/0 = NaN
}


int main(int, char **){
  UNITY_BEGIN();
  RUN_TEST(test_active_states_are_running_paused_threshold);

  RUN_TEST(test_alarm_trip_latches_until_acknowledged);
  RUN_TEST(test_alarm_keeps_first_reason);
  RUN_TEST(test_alarm_retrips_after_ack);
  RUN_TEST(test_alarm_ack_without_alarm_is_harmless);
  RUN_TEST(test_start_allowed_only_from_idle_states_without_alarm);

  RUN_TEST(test_runaway_disabled_never_trips);
  RUN_TEST(test_runaway_not_heating_never_trips);
  RUN_TEST(test_runaway_trips_after_window_without_rise);
  RUN_TEST(test_runaway_delta_of_exactly_5C_counts_as_heating);
  RUN_TEST(test_runaway_progress_restarts_window);
  RUN_TEST(test_runaway_leaving_heating_resets_window);
  RUN_TEST(test_runaway_stays_tripped_until_reset);
  RUN_TEST(test_runaway_survives_millis_wrap);
  RUN_TEST(test_runaway_quirk_cannot_arm_at_millis_zero);

  RUN_TEST(test_limits_normal);
  RUN_TEST(test_limits_boundaries_are_strict);
  RUN_TEST(test_limits_too_hot);
  RUN_TEST(test_limits_too_cold);
  RUN_TEST(test_limits_cold_wins_over_hot_on_inverted_config);
  RUN_TEST(test_limits_housing_independent_of_kiln);

  RUN_TEST(test_grace_zero_aborts_on_first_error);
  RUN_TEST(test_grace_tolerates_n_consecutive_errors);
  RUN_TEST(test_grace_good_reading_decrements_to_zero);
  RUN_TEST(test_grace_alternating_errors_never_abort);
  RUN_TEST(test_grace_one_error_per_two_good_reads_still_aborts_if_burst);

  RUN_TEST(test_on_time_clamping);
  RUN_TEST(test_on_time_invalid_pid_output_is_off);
  RUN_TEST(test_on_time_without_min_pulse);
  RUN_TEST(test_window_zero_output_is_always_off);
  RUN_TEST(test_window_below_min_pulse_never_switches);
  RUN_TEST(test_window_half_duty);
  RUN_TEST(test_window_on_time_latched_for_whole_window);
  RUN_TEST(test_window_full_duty_has_no_gap_at_boundaries);
  RUN_TEST(test_window_noisy_pid_at_most_one_pulse_per_window_and_min_lengths);
  RUN_TEST(test_window_first_window_latched_at_first_update);
  RUN_TEST(test_window_after_stall_catches_up_one_window_per_call);
  RUN_TEST(test_window_survives_millis_wrap);
  RUN_TEST(test_window_max_uint16_window);

  RUN_TEST(test_heartbeat_low_when_inactive);
  RUN_TEST(test_heartbeat_starts_high_and_toggles_every_half_period);
  RUN_TEST(test_heartbeat_10hz_at_loop_rate);
  RUN_TEST(test_heartbeat_stops_low_immediately_on_end_or_abort);
  RUN_TEST(test_heartbeat_restart_after_reactivation);
  RUN_TEST(test_heartbeat_records_max_loop_gap);
  RUN_TEST(test_heartbeat_survives_millis_wrap);

  RUN_TEST(test_rms_of_sine_removes_dc_bias);
  RUN_TEST(test_rms_of_flat_signal_is_zero);
  RUN_TEST(test_rms_empty_is_zero_and_reset_works);
  RUN_TEST(test_ct_normal_operation_is_ok);
  RUN_TEST(test_ct_current_when_off_needs_confirmation);
  RUN_TEST(test_ct_single_off_spike_is_ignored);
  RUN_TEST(test_ct_ignores_readings_right_after_a_switch);
  RUN_TEST(test_ct_welded_contactor_detected_across_short_off_periods);
  RUN_TEST(test_ct_off_threshold_is_strict);
  RUN_TEST(test_ct_low_current_when_on_reported_once_per_episode);
  RUN_TEST(test_ct_low_current_check_disabled_with_zero_min);
  RUN_TEST(test_ct_off_check_cannot_be_disabled_by_zero_min);

  RUN_TEST(test_load_refused_while_program_active);
  RUN_TEST(test_ramp_setpoint_never_passes_step_target);
  RUN_TEST(test_ramp_setpoint_already_past_target_is_pulled_back);
  RUN_TEST(test_step_deadline_with_monotonic_seconds);
  RUN_TEST(test_conf_line_split);
  RUN_TEST(test_parse_int_strict);
  RUN_TEST(test_parse_float_strict);
  RUN_TEST(test_parse_date_time);
  RUN_TEST(test_temp_stale_after_grace_plus_margin);
  RUN_TEST(test_ct_window_validity);
  RUN_TEST(test_boot_clean_start_has_no_alarm);
  RUN_TEST(test_boot_power_loss_mid_firing_latches_alarm);
  RUN_TEST(test_boot_abnormal_reset_latches_alarm);
  RUN_TEST(test_boot_unacknowledged_alarm_survives_power_cycle);
  RUN_TEST(test_cmd_start_follows_start_allowed);
  RUN_TEST(test_cmd_stops_only_when_active);
  RUN_TEST(test_cmd_pause_resume);
  RUN_TEST(test_cmd_load_and_quick_only_when_not_active);
  RUN_TEST(test_cmd_ack_and_retune);
  RUN_TEST(test_cmd_stop_classification);
  RUN_TEST(test_seq_first_step_ramps_from_kiln_temp);
  RUN_TEST(test_seq_pause_holds_set_point_and_step);
  RUN_TEST(test_seq_zero_ramp_sets_target_at_dwell);
  RUN_TEST(test_peak_target_is_highest_step);
  RUN_TEST(test_target_not_reached_tolerance);
  RUN_TEST(test_tc_type_codes);
  RUN_TEST(test_tc_cr0_expected);
  RUN_TEST(test_tc_decode_temperatures);
  RUN_TEST(test_tc_fault_bits_are_faults);
  RUN_TEST(test_tc_config_mismatch_means_no_chip);
  RUN_TEST(test_tc_fault_clear_bit_is_ignored);
  RUN_TEST(test_tc_fault_text);

  RUN_TEST(test_parse_valid_lines);
  RUN_TEST(test_parse_temperature_limit);
  RUN_TEST(test_parse_rejects_bad_characters);
  RUN_TEST(test_parse_rejects_wrong_field_count);
  RUN_TEST(test_parse_rejects_empty_fields);
  RUN_TEST(test_parse_rejects_oversized_fields);
  RUN_TEST(test_parse_bad_char_reported_before_format);
  RUN_TEST(test_parse_rejects_embedded_nul);
  RUN_TEST(test_parse_output_zeroed_on_failure);
  RUN_TEST(test_parse_max_length_line_does_not_read_past_len);

  RUN_TEST(test_ramp_rate_heating_and_cooling);
  RUN_TEST(test_ramp_rate_matches_original_formula);
  RUN_TEST(test_ramp_rate_zero_minutes_is_finite);
  return UNITY_END();
}
