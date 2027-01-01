/*
** Host firing simulation: whole programs against a thermal model, through the firmware's own step sequencer,
** PID library, relay window and safety checks (see firing_sim.h). Run: pio test -e native -f test_native_firing -v
** Set SIM_CSV_DIR to write a per-minute trace of each scenario (e.g. to plot or to compare with a real firing log).
*/
#include <unity.h>
#include <stdlib.h>
#include <string>
#include "firing_sim.h"

unsigned long g_sim_ms = 0;
unsigned long millis(){ return g_sim_ms; }

void setUp(){}
void tearDown(){}

static SimConfig cfg(const char *name){
  SimConfig c;
  static std::string path;
  if(const char *dir = getenv("SIM_CSV_DIR")){ path = std::string(dir) + "/" + name + ".csv"; c.csv_path = path.c_str(); }
  return c;
}

// temp C : ramp minutes : dwell minutes
static const std::vector<PROGRAM> BISQUE_04 = {{120,100,60},{600,288,0},{960,144,0},{1060,100,10}};
static const std::vector<PROGRAM> GLAZE_5   = {{120,100,0},{1080,384,0},{1186,106,10}};

static void assert_outputs_safe(const SimResult &r, const SimConfig &c){
  TEST_ASSERT_EQUAL_DOUBLE_MESSAGE(0, r.heat_after_end_s, "heater ON after the program ended or aborted");
  TEST_ASSERT_TRUE_MESSAGE(r.min_close_interval_s >= c.window_ms/1000.0 - 0.2, "more than one contactor close per window");
  TEST_ASSERT_TRUE_MESSAGE(r.min_on_s >= c.min_pulse_ms/1000.0 - 0.2, "ON pulse shorter than RELAY_MIN_PULSE_MS");
  TEST_ASSERT_TRUE_MESSAGE(r.min_off_s >= c.min_pulse_ms/1000.0 - 0.2, "OFF gap shorter than RELAY_MIN_PULSE_MS");
}

/*
** Normal firings: the program reaches its target without significant overshoot and ends cleanly
*/
void test_bisque_04_reaches_target(){
  SimConfig c = cfg("bisque04");
  SimResult r = run_firing(BISQUE_04, c); print_result("bisque 04", r);
  TEST_ASSERT_EQUAL(PR_ENDED, r.state);
  TEST_ASSERT_EQUAL_UINT8(0, r.error);
  TEST_ASSERT_FALSE(r.alarm);
  TEST_ASSERT_DOUBLE_WITHIN(10, 1060, r.peak_chamber);
  TEST_ASSERT_DOUBLE_WITHIN(10, 1060, r.final_dwell_min);
  TEST_ASSERT_TRUE(r.max_over_set < 10);     // true kiln temperature never more than 10 C above the set point
  assert_outputs_safe(r, c);
}

void test_glaze_5_reaches_target(){
  SimConfig c = cfg("glaze5");
  SimResult r = run_firing(GLAZE_5, c); print_result("glaze 5", r);
  TEST_ASSERT_EQUAL(PR_ENDED, r.state);
  TEST_ASSERT_EQUAL_UINT8(0, r.error);
  TEST_ASSERT_FALSE(r.alarm);
  TEST_ASSERT_DOUBLE_WITHIN(10, 1186, r.peak_chamber);
  TEST_ASSERT_DOUBLE_WITHIN(10, 1186, r.final_dwell_min);
  TEST_ASSERT_TRUE(r.max_over_set < 10);
  assert_outputs_safe(r, c);
}

void test_contactor_closes_at_most_once_per_window(){
  SimConfig c = cfg("glaze5");
  SimResult r = run_firing(GLAZE_5, c);
  // ~1100 closes per cone 5 firing with the 30 s window: size the contactor for its rated electrical life
  printf("[SIM] glaze 5: %u contactor closes in %.1f h\n", (unsigned)r.contactor_closes, r.end_s/3600);
  TEST_ASSERT_TRUE(r.contactor_closes <= (uint32_t)(r.end_s/(c.window_ms/1000.0)) + 1);
}

/*
** Faults the firmware must catch: both outputs off, program aborted with the right error
*/
void test_total_element_failure_aborts_with_runaway(){
  SimConfig c = cfg("glaze5_dead"); c.element_fail_at_s = 2*3600; c.element_fail_factor = 0;
  SimResult r = run_firing(GLAZE_5, c); print_result("glaze 5, no power from 2h", r);
  TEST_ASSERT_EQUAL(PR_ABORTED, r.state);
  TEST_ASSERT_EQUAL_UINT8(PR_ERR_THERMAL_RUNAWAY, r.error);
  TEST_ASSERT_TRUE(r.end_s - c.element_fail_at_s <= c.runaway_min*60 + 30);
  assert_outputs_safe(r, c);
}

void test_thermocouple_out_of_kiln_aborts_with_runaway(){
  SimConfig c = cfg("glaze5_tcout"); c.tc_out_at_s = 3*3600;
  SimResult r = run_firing(GLAZE_5, c); print_result("glaze 5, TC out at 3h", r);
  TEST_ASSERT_EQUAL(PR_ABORTED, r.state);
  TEST_ASSERT_EQUAL_UINT8(PR_ERR_THERMAL_RUNAWAY, r.error);
  TEST_ASSERT_TRUE(r.end_s - c.tc_out_at_s <= c.runaway_min*60 + 30);
  assert_outputs_safe(r, c);
}

void test_thermocouple_out_near_top_aborts_with_runaway(){
  // near peak temperature full power climbs slowly, so the ~20 min of blind full power overshoots less
  SimConfig c = cfg("glaze5_tcout_top"); c.tc_out_at_s = 8.5*3600;
  SimResult r = run_firing(GLAZE_5, c); print_result("glaze 5, TC out at 8.5h", r);
  TEST_ASSERT_EQUAL(PR_ABORTED, r.state);
  TEST_ASSERT_EQUAL_UINT8(PR_ERR_THERMAL_RUNAWAY, r.error);
  TEST_ASSERT_TRUE(r.end_s - c.tc_out_at_s <= c.runaway_min*60 + 30);
  assert_outputs_safe(r, c);
}

void test_max_temperature_aborts(){
  SimConfig c = cfg("glaze5_maxtemp"); c.max_temp = 1100;
  SimResult r = run_firing(GLAZE_5, c); print_result("glaze 5, MAX_Temperature 1100", r);
  TEST_ASSERT_EQUAL(PR_ABORTED, r.state);
  TEST_ASSERT_EQUAL_UINT8(PR_ERR_TOO_HOT, r.error);
  TEST_ASSERT_TRUE(r.peak_chamber < c.max_temp + 5);
  assert_outputs_safe(r, c);
}

/*
** Underfiring: steps are time-based and the runaway check only needs 5 C per Thermal_Runaway minutes, so a kiln short of
** power still climbs "fast enough" until close to its ceiling and the program runs to its end below target.
** The end-of-program check (target_not_reached) latches the alarm with error 18 instead of ending silently.
*/
void test_weak_elements_end_with_target_not_reached_alarm(){
  SimConfig c = cfg("glaze5_weak"); c.power_factor = 0.8;
  SimResult r = run_firing(GLAZE_5, c); print_result("glaze 5, elements at 80%", r);
  TEST_ASSERT_EQUAL(PR_ENDED, r.state);
  TEST_ASSERT_EQUAL_UINT8(PR_ERR_TARGET_NOT_REACHED, r.error);
  TEST_ASSERT_TRUE(r.alarm);
  TEST_ASSERT_TRUE(r.peak_chamber < 1186 - 50);
  assert_outputs_safe(r, c);
}

void test_half_power_mid_firing_ends_with_target_not_reached_alarm(){
  SimConfig c = cfg("glaze5_halfpower"); c.element_fail_at_s = 4*3600; c.element_fail_factor = 0.5;
  SimResult r = run_firing(GLAZE_5, c); print_result("glaze 5, half power from 4h", r);
  TEST_ASSERT_EQUAL(PR_ENDED, r.state);
  TEST_ASSERT_EQUAL_UINT8(PR_ERR_TARGET_NOT_REACHED, r.error);
  TEST_ASSERT_TRUE(r.alarm);
  assert_outputs_safe(r, c);
}

void test_slightly_weak_kiln_within_tolerance_no_alarm(){
  // 95% power: the last ramp lags a little, the dwell still gets within the tolerance - no false alarm
  SimConfig c = cfg("glaze5_95"); c.power_factor = 0.95;
  SimResult r = run_firing(GLAZE_5, c); print_result("glaze 5, elements at 95%", r);
  TEST_ASSERT_EQUAL(PR_ENDED, r.state);
  TEST_ASSERT_EQUAL_UINT8(0, r.error);
  TEST_ASSERT_FALSE(r.alarm);
}

void test_controlled_cooling_tail_no_alarm(){
  // peak 1186, then a controlled cool to 950: the kiln is judged on its peak, not on the last step
  static const std::vector<PROGRAM> GLAZE_5_COOL = {{120,100,0},{1080,384,0},{1186,106,10},{950,120,30}};
  SimConfig c = cfg("glaze5_cool");
  SimResult r = run_firing(GLAZE_5_COOL, c); print_result("glaze 5 + controlled cool", r);
  TEST_ASSERT_EQUAL(PR_ENDED, r.state);
  TEST_ASSERT_EQUAL_UINT8(0, r.error);
  TEST_ASSERT_FALSE(r.alarm);
  assert_outputs_safe(r, c);
}

void test_threshold_turns_weak_elements_into_an_alarm(){
  // PID_Temp_Threshold holds the step until the kiln catches up; a kiln that can't, stalls and trips runaway
  SimConfig c = cfg("glaze5_weak_threshold"); c.power_factor = 0.8; c.threshold = 20;
  SimResult r = run_firing(GLAZE_5, c); print_result("glaze 5, 80%, threshold 20", r);
  TEST_ASSERT_EQUAL(PR_ABORTED, r.state);
  TEST_ASSERT_EQUAL_UINT8(PR_ERR_THERMAL_RUNAWAY, r.error);
  TEST_ASSERT_TRUE(r.threshold_s > 0);
  assert_outputs_safe(r, c);
}

void test_threshold_does_not_disturb_a_healthy_firing(){
  SimConfig c = cfg("glaze5_threshold"); c.threshold = 20;
  SimResult r = run_firing(GLAZE_5, c); print_result("glaze 5, threshold 20", r);
  TEST_ASSERT_EQUAL(PR_ENDED, r.state);
  TEST_ASSERT_EQUAL_UINT8(0, r.error);
  TEST_ASSERT_DOUBLE_WITHIN(10, 1186, r.peak_chamber);
  assert_outputs_safe(r, c);
}

int main(int, char **){
  UNITY_BEGIN();
  RUN_TEST(test_bisque_04_reaches_target);
  RUN_TEST(test_glaze_5_reaches_target);
  RUN_TEST(test_contactor_closes_at_most_once_per_window);
  RUN_TEST(test_total_element_failure_aborts_with_runaway);
  RUN_TEST(test_thermocouple_out_of_kiln_aborts_with_runaway);
  RUN_TEST(test_thermocouple_out_near_top_aborts_with_runaway);
  RUN_TEST(test_max_temperature_aborts);
  RUN_TEST(test_weak_elements_end_with_target_not_reached_alarm);
  RUN_TEST(test_half_power_mid_firing_ends_with_target_not_reached_alarm);
  RUN_TEST(test_slightly_weak_kiln_within_tolerance_no_alarm);
  RUN_TEST(test_controlled_cooling_tail_no_alarm);
  RUN_TEST(test_threshold_turns_weak_elements_into_an_alarm);
  RUN_TEST(test_threshold_does_not_disturb_a_healthy_firing);
  return UNITY_END();
}
