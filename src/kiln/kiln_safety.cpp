/*
** Pure safety / control logic - see kiln_safety.h. Bodies moved unchanged from the .ino files.
*/
#include "kiln_safety.h"
#include <math.h>

void AlarmLatch::trip(uint8_t why){
  if(!latched){
    latched=true;
    reason=why;
  }
}

void AlarmLatch::acknowledge(){
  latched=false;
  reason=0;
}

bool start_allowed(PROGRAM_RUN_STATE state, bool alarm_latched){
  if(alarm_latched) return false;
  return state==PR_READY || state==PR_ENDED || state==PR_ABORTED;
}


void RunawayDetector::reset(){
  start_ms=0;
  base_temp=0;
}

bool RunawayDetector::update(uint32_t now_ms, double set_temp, double kiln_temp, uint16_t window_min){

  if(!window_min){ reset(); return false; }            // feature disabled

  if(set_temp - kiln_temp >= RUNAWAY_MIN_DELTA){       // we are asking for heat
    if(!start_ms){                                     // start new window
      start_ms=now_ms;
      base_temp=kiln_temp;
    }else if(kiln_temp >= base_temp+RUNAWAY_MIN_RISE){ // making progress - restart window from here
      start_ms=now_ms;
      base_temp=kiln_temp;
    }else if(now_ms-start_ms > (uint32_t)window_min*60000UL){
      return true;
    }
  }else reset();                                       // at/above setpoint, dwell reached or cooling - nothing to watch
  return false;
}


LimitResult check_limits(double kiln_temp, double case_temp, double min_temp, double max_temp, double max_housing_temp){
LimitResult r={false,false,false};

  if(kiln_temp<min_temp) r.too_cold=true;
  else if(kiln_temp>max_temp) r.too_hot=true;
  if(case_temp>max_housing_temp) r.housing_too_hot=true;
  return r;
}


bool grace_on_error(uint8_t &errors, uint8_t grace_count){
  if(errors<grace_count){
    errors++;
    return false;
  }
  return true;
}

void grace_on_ok(uint8_t &errors){
  if(errors>0) errors--;
}


uint32_t relay_on_time(double pid_on_ms, uint16_t window_ms, uint16_t min_pulse_ms){
  if(!(pid_on_ms >= min_pulse_ms) || !(pid_on_ms > 0)) return 0;             // too short, zero, negative or NaN -> OFF
  if(pid_on_ms >= window_ms || pid_on_ms > (double)window_ms - min_pulse_ms) return (uint32_t)window_ms+1; // full, or OFF gap too short -> ON all window
  return (uint32_t)pid_on_ms;
}

void RelayWindow::begin(uint32_t now_ms){
  start_ms=now_ms;
  on_ms=0;
  latched=false;
}

bool RelayWindow::update(uint32_t now_ms, uint16_t window_ms, double pid_on_ms, uint16_t min_pulse_ms){
  if(now_ms - start_ms > window_ms){        // time to shift the relay window
    start_ms += window_ms;
    latched=false;
  }
  if(!latched){
    on_ms=relay_on_time(pid_on_ms, window_ms, min_pulse_ms);
    latched=true;
  }
  return now_ms - start_ms < on_ms;
}


bool Heartbeat::update(uint32_t now_ms, bool active, uint16_t half_period_ms){
  if(!active){
    running=false;
    level=false;
    return level;
  }
  if(!running){                             // program just became active
    running=true;
    level=true;
    last_toggle_ms=last_update_ms=now_ms;
    max_gap_ms=0;
    return level;
  }
  if(now_ms-last_update_ms > max_gap_ms) max_gap_ms=now_ms-last_update_ms;
  last_update_ms=now_ms;
  if(now_ms-last_toggle_ms >= half_period_ms){
    level=!level;
    last_toggle_ms=now_ms;
  }
  return level;
}


double RmsAccumulator::rms() const {
  if(!n) return 0;
  double mean=sum/n;
  double var=sumsq/n - mean*mean;
  return var>0 ? sqrt(var) : 0;
}

uint8_t CurrentCheck::update(double irms_a, bool heater_cmd_on, uint32_t ms_since_change,
                             double off_max_a, double on_min_a, uint32_t settle_ms, uint8_t confirm){
  if(ms_since_change < settle_ms) return CT_OK;          // too close to a switch - no evidence either way

  if(!heater_cmd_on){
    if(irms_a > off_max_a){
      if(off_count<confirm) off_count++;
      if(off_count>=confirm) return CT_CURRENT_WHEN_OFF;
    }else off_count=0;
  }else{
    if(on_min_a>0 && irms_a < on_min_a){
      if(low_count<confirm) low_count++;
      if(low_count>=confirm && !low_reported){
        low_reported=true;
        return CT_LOW_CURRENT_WHEN_ON;
      }
    }else{
      low_count=0;
      low_reported=false;
    }
  }
  return CT_OK;
}


double ramp_setpoint(double set_c, double incr_c, double target_c){
  if(incr_c>0){
    double n=set_c+incr_c;
    return n>target_c ? target_c : n;
  }
  if(incr_c<0){
    double n=set_c+incr_c;
    return n<target_c ? target_c : n;
  }
  return set_c;
}


TcReading decode_max31856(const uint8_t r[16], uint8_t expect_cr0, uint8_t expect_cr1){
  TcReading t={TC_OK, r[15], 0, 0};
  if((uint8_t)(r[0] & ~MAX31856_CR0_FAULTCLR)!=expect_cr0 || r[1]!=expect_cr1){
    t.status=TC_NO_CHIP;
    return t;
  }
  int32_t ltc=((int32_t)r[12]<<16)|((int32_t)r[13]<<8)|r[14];   // 19-bit signed in bits 23..5
  if(ltc & 0x800000) ltc-=0x1000000;
  t.tc_c=(ltc/32)*0.0078125;
  int32_t cj=((int32_t)r[10]<<8)|r[11];                           // 14-bit signed in bits 15..2
  if(cj & 0x8000) cj-=0x10000;
  t.cj_c=(cj/4)*0.015625;
  if(t.sr) t.status=TC_FAULT;
  return t;
}

void max31856_fault_text(uint8_t sr, char *buf, unsigned len){
  static const char *names[8]={"OPEN","OV/UV","TC_LOW","TC_HIGH","CJ_LOW","CJ_HIGH","TC_RANGE","CJ_RANGE"};
  if(!len) return;
  buf[0]=0;
  unsigned n=0;
  for(int b=7;b>=0;b--){
    if(!(sr & (1<<b))) continue;
    for(const char *p=(n?" ":""); *p && n+1<len; ) buf[n++]=*p++;
    for(const char *p=names[b]; *p && n+1<len; ) buf[n++]=*p++;
    buf[n]=0;
  }
}


uint8_t parse_program_line(const char *line, uint8_t len, uint16_t max_temp, uint16_t out[3]){
uint32_t val[3]={0,0,0};
uint8_t field=0,digits=0;

  out[0]=out[1]=out[2]=0;
  for(uint8_t i=0;i<len;i++)                         // characters first, so "620.5:..." still reports a bad char
    if(!((line[i]>='0' && line[i]<='9') || line[i]==':')) return PRG_LINE_BAD_CHAR;

  for(uint8_t i=0;i<len;i++){
    if(line[i]==':'){
      if(!digits || field==2) return PRG_LINE_BAD_FORMAT;   // empty field or a 4th field
      field++;
      digits=0;
    }else{
      if(++digits>5) return PRG_LINE_BAD_FORMAT;
      val[field]=val[field]*10+(uint32_t)(line[i]-'0');
    }
  }
  if(field!=2 || !digits) return PRG_LINE_BAD_FORMAT;       // fewer than 3 fields, or empty last field
  for(uint8_t f=0;f<3;f++) if(val[f]>65535) return PRG_LINE_BAD_FORMAT;
  if(val[0]>max_temp) return PRG_LINE_TOO_HOT;

  out[0]=(uint16_t)val[0];
  out[1]=(uint16_t)val[1];
  out[2]=(uint16_t)val[2];
  return PRG_LINE_OK;
}


float ramp_rate_per_s(double from_temp, double to_temp, uint16_t togo_min){
  if(!togo_min) return 0;
  return (float)(to_temp-from_temp)/(togo_min*60);
}
