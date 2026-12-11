/*
** Pure safety / control logic - see kiln_safety.h. Bodies moved unchanged from the .ino files.
*/
#include "kiln_safety.h"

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


bool relay_window_update(uint32_t now_ms, uint32_t &window_start_ms, uint16_t window_ms, double on_time_ms){
  if(now_ms - window_start_ms > window_ms){ // time to shift the relay window
    window_start_ms += window_ms;
  }
  return on_time_ms > now_ms - window_start_ms;
}


uint8_t parse_program_line(const char *p_line, uint8_t len, uint16_t max_temp, uint16_t prg[3]){
uint8_t a=len,pos=2;
int multi=1;

  prg[2]=0;prg[1]=prg[0]=0;
  while(a--){
    if(p_line[a]=='\0') continue;
    if(p_line[a]<48 || p_line[a]>58) return 3;  // if this are not numbers or : - exit
    if(p_line[a]==58){ // separator :
      multi=1;
      pos--;
    }else{
      prg[pos]+=multi*(p_line[a]-48);
      multi*=10;
    }
  }
  if(prg[0]>max_temp) return 4;   // check if we do not exceed max temperature
  return 0;
}
