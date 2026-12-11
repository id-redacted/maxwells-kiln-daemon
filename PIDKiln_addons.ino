#include <Preferences.h>   // NVS - persisted firing flag and alarm latch
/*
** Function for relays (SSR, EMR) and temperature sensors
**
*/
SPIClass *ESP32_SPI = new SPIClass(HSPI);

#ifdef TC_CHIP_MAX31856
/*
** MAX31856 driver - register level, no library. The decoding and checks are in src/kiln (decode_max31856).
** Continuous conversion (~100 ms at 60 Hz), so a read never waits.
*/
#define MAX31856_SPI SPISettings(1000000, MSBFIRST, SPI_MODE1)
#define MAX31856_CR1_EXPECTED(type) ((uint8_t)tc_type_code(type))   // 1 sample (no averaging) + type

void MAX31856_write(uint8_t cs, uint8_t reg, uint8_t val){
  ESP32_SPI->beginTransaction(MAX31856_SPI);
  digitalWrite(cs, LOW);
  ESP32_SPI->transfer(reg | 0x80);
  ESP32_SPI->transfer(val);
  digitalWrite(cs, HIGH);
  ESP32_SPI->endTransaction();
}

// All 16 registers in one transaction - configuration, temperatures and faults from one consistent snapshot
void MAX31856_read_all(uint8_t cs, uint8_t regs[16]){
  ESP32_SPI->beginTransaction(MAX31856_SPI);
  digitalWrite(cs, LOW);
  ESP32_SPI->transfer(0x00);
  for(uint8_t i=0;i<16;i++) regs[i]=ESP32_SPI->transfer(0xFF);
  digitalWrite(cs, HIGH);
  ESP32_SPI->endTransaction();
}

void MAX31856_setup(uint8_t cs, char type){
  pinMode(cs, OUTPUT);
  digitalWrite(cs, HIGH);
  MAX31856_write(cs, 0x00, MAX31856_CR0_EXPECTED(TC_MAINS_HZ) & 0x7F);   // stop conversions - filter may only change then
  MAX31856_write(cs, 0x01, MAX31856_CR1_EXPECTED(type));
  MAX31856_write(cs, 0x09, 0x00);                                       // no cold-junction offset
  MAX31856_write(cs, 0x00, MAX31856_CR0_EXPECTED(TC_MAINS_HZ) | MAX31856_CR0_FAULTCLR);   // start, clear faults
}

// Read one MAX31856. Returns the decoded reading; logs any fault.
TcReading MAX31856_read(uint8_t cs, char type, const char *name){
  uint8_t regs[16];
  MAX31856_read_all(cs, regs);
  TcReading t=decode_max31856(regs, MAX31856_CR0_EXPECTED(TC_MAINS_HZ), MAX31856_CR1_EXPECTED(type));
  if(t.status==TC_NO_CHIP){
    DBG dbgLog(LOG_ERR,"[ADDONS] MAX31856 for %s did not respond or lost its configuration (CR0=0x%02X CR1=0x%02X, expected 0x%02X 0x%02X)\n",
      name, regs[0], regs[1], MAX31856_CR0_EXPECTED(TC_MAINS_HZ), MAX31856_CR1_EXPECTED(type));
  }else if(t.status==TC_FAULT){
    char txt[64];
    max31856_fault_text(t.sr, txt, sizeof(txt));
    DBG dbgLog(LOG_ERR,"[ADDONS] %s fault 0x%02X: %s%s\n", name, t.sr, txt, (t.sr & 0x01) ? " - thermocouple open/not connected" : "");
  }
  return t;
}
#else
#include <MAX31855.h>
MAX31855 ThermocoupleA(MAXCS1);
#endif

// Current transformer - see ENERGY_MON_PIN in PIDKiln.h. One reader (Power_Loop task); checks in src/kiln (CurrentCheck).
#ifdef ENERGY_MON_PIN
#define ENERGY_IGNORE_VALUE 0.4   // A - below this counts as 0 for energy logging (noise)
volatile float CT_Irms=0;                 // last measured heater current (A)
volatile uint8_t CT_Fault=CT_OK;          // set by Power_Loop, handled (abort/alarm) in Program_Loop
uint16_t CT_Low_Warnings=0;               // low-current-while-ON warnings in the current program
static CurrentCheck CT_Check;
#endif
uint16_t Energy_Wattage=0;        // keeping present power consumtion in Watts
double Energy_Usage=0;            // total energy used (Wh)
bool EMR_On=false;                        // safety contactor commanded ON
volatile uint32_t Heater_cmd_changed_ms=0;// last change of (SSR_On && EMR_On) or either output - for the CT settle time

// If you have second thermoucouple
#if defined(MAXCS2) && !defined(TC_CHIP_MAX31856)
MAX31855 ThermocoupleB(MAXCS2);
#endif

boolean SSR_On; // just to narrow down state changes.. I don't know if this is needed/faster

// Simple functions to enable/disable SSR - for clarity, everything is separate
//
void Enable_SSR(){
  if(!SSR_On){
    digitalWrite(SSR1_RELAY_PIN, HIGH);
#ifdef SSR2_RELAY_PIN
    digitalWrite(SSR2_RELAY_PIN, HIGH);
#endif
    SSR_On=true;
    Heater_cmd_changed_ms=millis();
  }
}

void Disable_SSR(){
  if(SSR_On){
    digitalWrite(SSR1_RELAY_PIN, LOW);
#ifdef SSR2_RELAY_PIN
    digitalWrite(SSR2_RELAY_PIN, LOW);
#endif
    SSR_On=false;
    Heater_cmd_changed_ms=millis();
  }
}

// Both heater outputs OFF, written to the pins unconditionally (doesn't trust the SSR_On/EMR_On flags, which another
// task may have changed in between). Program_Loop calls this on every idle iteration, so "no active program =>
// both contactors open" holds within 10 ms even if a race left an output ON.
void Force_Outputs_Off(){
  digitalWrite(SSR1_RELAY_PIN, LOW);
#ifdef SSR2_RELAY_PIN
  digitalWrite(SSR2_RELAY_PIN, LOW);
#endif
  digitalWrite(EMR_RELAY_PIN, LOW);
  if(SSR_On || EMR_On) Heater_cmd_changed_ms=millis();
  SSR_On=false;
  EMR_On=false;
}

void Enable_EMR(){
  digitalWrite(EMR_RELAY_PIN, HIGH);
  if(!EMR_On){ EMR_On=true; Heater_cmd_changed_ms=millis(); }
}

void Disable_EMR(){
  digitalWrite(EMR_RELAY_PIN, LOW);
  if(EMR_On){ EMR_On=false; Heater_cmd_changed_ms=millis(); }
}

void print_bits(uint32_t raw){
    for (int i = 31; i >= 0; i--)
    {
        bool b = bitRead(raw, i);
        Serial.print(b);
    }

Serial.println();
}


#ifdef TC_CHIP_MAX31856
// ThermocoupleA (kiln) temperature readout - MAX31856. Same error handling as the MAX31855 version below:
// no chip / lost configuration -> immediate abort; thermocouple faults -> error-grace counter, stale kiln_temp kept.
//
// Re-configure a MAX31856 that lost its configuration (supply glitch) - only while idle, at most every 10 s
void MAX31856_recover(uint8_t cs, char type, const char *name){
static uint32_t last=0;
  if(program_is_active(Program_run_state) || millis()-last<10000) return;
  last=millis();
  DBG dbgLog(LOG_ERR,"[ADDONS] Re-initialising MAX31856 %s\n",name);
  MAX31856_setup(cs, type);
}

void Update_TemperatureA(){
static bool seeded=false;
  TcReading t=MAX31856_read(MAXCS1, TC_A_TYPE, "ThermocoupleA");

  if(t.status==TC_NO_CHIP){
    ABORT_Program(PR_ERR_MAX31A_NC);
    MAX31856_recover(MAXCS1, TC_A_TYPE, "ThermocoupleA");
    return;
  }
  if(t.status==TC_FAULT){
    if(!grace_on_error(TempA_errors,Prefs[PRF_ERROR_GRACE_COUNT].value.uint8)){
      DBG dbgLog(LOG_ERR,"[ADDONS] ThermocoupleA had an error but we are still below grace threshold - continue. Error %d of %d\n",TempA_errors,Prefs[PRF_ERROR_GRACE_COUNT].value.uint8);
    }else{
      ABORT_Program(PR_ERR_MAX31A_INT_ERR);
    }
    return;
  }

  int_temp = (int_temp+t.cj_c)/2;
  if(!seeded){ kiln_temp=t.tc_c; seeded=true; }   // start from the real temperature, not 20 C through the filter
  else kiln_temp=(kiln_temp*0.9+t.tc_c*0.1);    // We try to make bigger hysteresis
  TempA_last_ok_ms=millis();
  grace_on_ok(TempA_errors);  // Lower errors count after proper readout

  DBG dbgLog(LOG_DEBUG, "[ADDONS] Temperature sensor A readout: Internal temp = %.1f \t Last temp = %.1f \t Average kiln temp = %.1f\n", int_temp, t.tc_c, kiln_temp);
}

#ifdef MAXCS2
// ThermocoupleB (housing) temperature readout - MAX31856
//
void Update_TemperatureB(){
static bool seeded=false;
  TcReading t=MAX31856_read(MAXCS2, TC_B_TYPE, "ThermocoupleB");

  if(t.status==TC_NO_CHIP){
    ABORT_Program(PR_ERR_MAX31B_NC);
    MAX31856_recover(MAXCS2, TC_B_TYPE, "ThermocoupleB");
    return;
  }
  if(t.status==TC_FAULT){
    if(!grace_on_error(TempB_errors,Prefs[PRF_ERROR_GRACE_COUNT].value.uint8)){
      DBG dbgLog(LOG_ERR,"[ADDONS] ThermocoupleB had an error but we are still below grace threshold - continue. Error %d of %d\n",TempB_errors,Prefs[PRF_ERROR_GRACE_COUNT].value.uint8);
    }else{
      ABORT_Program(PR_ERR_MAX31B_INT_ERR);
    }
    return;
  }

  int_temp = (int_temp+t.cj_c)/2;
  if(!seeded){ case_temp=t.tc_c; seeded=true; }
  else case_temp=(case_temp*0.8+t.tc_c*0.2);    // We try to make bigger hysteresis
  grace_on_ok(TempB_errors);  // Lower errors count after proper readout

  DBG dbgLog(LOG_DEBUG,"[ADDONS] Temperature sensor B readout: Internal temp = %.1f \t Last temp = %.1f \t Average case temp = %.1f\n", int_temp, t.tc_c, case_temp);
}
#endif

#else  // legacy MAX31855

// ThermocoupleA temperature readout
//
void Update_TemperatureA(){
uint32_t raw;
double kiln_tmp1;

  raw = ThermocoupleA.readRawData();
//Serial.print("A");
//print_bits(raw);

  if(!raw){ // probably MAX31855 not connected
    DBG dbgLog(LOG_ERR,"[ADDONS] MAX31855 for ThermocoupleA did not respond\n");
    ABORT_Program(PR_ERR_MAX31A_NC);
    return;
  }
  if(ThermocoupleA.detectThermocouple(raw) != MAX31855_THERMOCOUPLE_OK){
    switch (ThermocoupleA.detectThermocouple())
    {
      case MAX31855_THERMOCOUPLE_SHORT_TO_VCC:
        DBG dbgLog(LOG_ERR,"[ADDONS] ThermocoupleA short to VCC\n");
        break;

      case MAX31855_THERMOCOUPLE_SHORT_TO_GND:
        DBG dbgLog(LOG_ERR,"[ADDONS] ThermocoupleA short to GND\n");
        break;

      case MAX31855_THERMOCOUPLE_NOT_CONNECTED:
        DBG dbgLog(LOG_ERR,"[ADDONS] ThermocoupleA not connected\n");
        break;

      default:
        DBG dbgLog(LOG_ERR,"[ADDONS] ThermocoupleA unknown error, check spi cable\n");
        break;
    }
    if(!grace_on_error(TempA_errors,Prefs[PRF_ERROR_GRACE_COUNT].value.uint8)){
      DBG dbgLog(LOG_ERR,"[ADDONS] ThermocoupleA had an error but we are still below grace threshold - continue. Error %d of %d\n",TempA_errors,Prefs[PRF_ERROR_GRACE_COUNT].value.uint8);
    }else{
      ABORT_Program(PR_ERR_MAX31A_INT_ERR);
    }
    return;
  }

  kiln_tmp1 = ThermocoupleA.getColdJunctionTemperature(raw); 
  int_temp = (int_temp+kiln_tmp1)/2;
  
  kiln_tmp1 = ThermocoupleA.getTemperature(raw);
  kiln_temp=(kiln_temp*0.9+kiln_tmp1*0.1);    // We try to make bigger hysteresis
  TempA_last_ok_ms=millis();

  grace_on_ok(TempA_errors);  // Lower errors count after proper readout
  
  DBG dbgLog(LOG_DEBUG, "[ADDONS] Temperature sensor A readout: Internal temp = %.1f \t Last temp = %.1f \t Average kiln temp = %.1f\n", int_temp, kiln_tmp1, kiln_temp); 
}


#ifdef MAXCS2
// ThermocoupleB temperature readout
//
void Update_TemperatureB(){
uint32_t raw;
double case_tmp1;

  raw = ThermocoupleB.readRawData();
//Serial.print("B");
//print_bits(raw);
  if(!raw){ // probably MAX31855 not connected
    DBG dbgLog(LOG_ERR,"[ADDONS] MAX31855 for ThermocoupleB did not respond\n");
    ABORT_Program(PR_ERR_MAX31B_NC);
    return;
  }
  if(ThermocoupleB.detectThermocouple(raw) != MAX31855_THERMOCOUPLE_OK){
    switch (ThermocoupleB.detectThermocouple())
    {
      case MAX31855_THERMOCOUPLE_SHORT_TO_VCC:
        DBG dbgLog(LOG_ERR,"[ADDONS] ThermocoupleB short to VCC\n");
        break;

      case MAX31855_THERMOCOUPLE_SHORT_TO_GND:
        DBG dbgLog(LOG_ERR,"[ADDONS] ThermocoupleB short to GND\n");
        break;

      case MAX31855_THERMOCOUPLE_NOT_CONNECTED:
        DBG dbgLog(LOG_ERR,"[ADDONS] ThermocoupleB not connected\n");
        break;

      default:
        DBG dbgLog(LOG_ERR,"[ADDONS] ThermocoupleB unknown error, check spi cable\n");
        break;
    }
    if(!grace_on_error(TempB_errors,Prefs[PRF_ERROR_GRACE_COUNT].value.uint8)){
      DBG dbgLog(LOG_ERR,"[ADDONS] ThermocoupleB had an error but we are still below grace threshold - continue. Error %d of %d\n",TempB_errors,Prefs[PRF_ERROR_GRACE_COUNT].value.uint8);
    }else{
      ABORT_Program(PR_ERR_MAX31B_INT_ERR);
    }
    return;
  }

  case_tmp1 = ThermocoupleB.getColdJunctionTemperature(raw); 
  int_temp = (int_temp+case_tmp1)/2;
  
  case_tmp1 = ThermocoupleB.getTemperature(raw);
  case_temp=(case_temp*0.8+case_tmp1*0.2);    // We try to make bigger hysteresis
  
  grace_on_ok(TempB_errors);  // Lower errors count after proper readout

  DBG dbgLog(LOG_DEBUG,"[ADDONS] Temperature sensor B readout: Internal temp = %.1f \t Last temp = %.1f \t Average case temp = %.1f\n", int_temp, case_tmp1, case_temp); 
}
#endif


#endif  // TC_CHIP_MAX31856


// Measure heater current (CT), log energy and run the CT checks. Only called from Power_Loop - the one CT reader.
//
void Read_Energy_INPUT(){
#ifdef ENERGY_MON_PIN
RmsAccumulator acc;
static uint32_t last=0;
static uint8_t cnt=0;

  // Snapshot the command before and after sampling: a switch during the window makes the reading ambiguous
  bool cmd=SSR_On && EMR_On;
  uint32_t changed=Heater_cmd_changed_ms;
  uint32_t start=millis();
  uint32_t t0=micros(), prev=t0, max_gap=0;
  while(micros()-t0 < 2*1000000UL/MAINS_HZ){   // 2 whole mains cycles
    acc.add(analogReadMilliVolts(ENERGY_MON_PIN));
    uint32_t t=micros();
    if(t-prev>max_gap) max_gap=t-prev;
    prev=t;
  }
  float irms=acc.rms()/1000.0*CT_AMPS_PER_VOLT;
  CT_Irms=irms;

  // Energy logging
  Energy_Wattage=(irms<ENERGY_IGNORE_VALUE) ? 0 : (uint16_t)(irms*MAINS_VOLTAGE);
  if(last) Energy_Usage+=(double)Energy_Wattage*(millis()-last)/3600000.0;   // Wh
  last=millis();

  if(cnt++>20){
    DBG dbgLog(LOG_DEBUG,"[ADDONS] CT: %.2f A (%u samples), heater cmd:%d, %u W, %.1f Wh\n",irms,(unsigned)acc.n,(int)cmd,Energy_Wattage,Energy_Usage);
    cnt=0;
  }

  if(cmd!=(SSR_On && EMR_On) || changed!=Heater_cmd_changed_ms) return;   // switched during the window - skip the checks
  if(!ct_window_ok(acc.n,max_gap)){   // preempted mid-window: the RMS is wrong - no evidence either way
    if(cnt==1) DBG dbgLog(LOG_DEBUG,"[ADDONS] CT window discarded: %u samples, max gap %u us\n",(unsigned)acc.n,(unsigned)max_gap);
    return;
  }
  switch(CT_Check.update(irms,cmd,start-changed,CT_OFF_MAX_A,Prefs[PRF_CT_ON_MIN].value.vfloat,CT_SETTLE_MS,CT_CONFIRM)){
    case CT_CURRENT_WHEN_OFF:
      CT_Fault=CT_CURRENT_WHEN_OFF;   // Program_Loop aborts / raises the alarm
      break;
    case CT_LOW_CURRENT_WHEN_ON:
      CT_Low_Warnings++;
      DBG dbgLog(LOG_ERR,"[ADDONS] !!! WARNING: heater current %.1f A while ON (expected >= %.1f A) - failed element, contactor not closing or blown fuse?\n",irms,Prefs[PRF_CT_ON_MIN].value.vfloat);
      break;
    default:
      break;
  }
#endif
}


// Current transformer reader task (the only reader of the CT)
//
void Power_Loop(void * parameter){
  for(;;){
    Read_Energy_INPUT();  // samples for 2 mains cycles (~33 ms at 60 Hz)
    vTaskDelay( CT_PERIOD_MS / portTICK_PERIOD_MS );
  }
}


// Latch the alarm (ALARM_PIN HIGH) until a human acknowledges it. Blocks starting a program while latched.
//
/*
** Persistent state in NVS (survives power loss, unlike RAM/RTC memory):
**   "firing" = 1 from START until END/ABORT - found set at boot means a firing was cut short (power loss)
**   "alarm"  = latched alarm reason until acknowledged - an unacknowledged alarm comes back after a power cycle
** Only a few writes per firing (NVS wear-levels); values are cached so unchanged values aren't rewritten.
*/
Preferences Persist;
bool Persist_ok=false;
int16_t Persist_firing_cache=-1, Persist_alarm_cache=-1;

void Persist_begin(){
  Persist_ok=Persist.begin("pidkiln", false);
  if(!Persist_ok) DBG dbgLog(LOG_ERR,"[ADDONS] !!! NVS not available - a power loss mid-firing will NOT be detected\n");
}
bool Persist_get_firing(){
  if(!Persist_ok) return false;
  Persist_firing_cache=Persist.getUChar("firing",0) ? 1 : 0;
  return Persist_firing_cache;
}
uint8_t Persist_get_alarm(){
  if(!Persist_ok) return 0;
  Persist_alarm_cache=Persist.getUChar("alarm",0);
  return (uint8_t)Persist_alarm_cache;
}
void Persist_firing(bool on){
  if(!Persist_ok || Persist_firing_cache==(int16_t)on) return;
  if(Persist.putUChar("firing",on)) Persist_firing_cache=on;
  else DBG dbgLog(LOG_ERR,"[ADDONS] !!! NVS write (firing=%d) failed\n",(int)on);
}
void Persist_alarm(uint8_t reason){
  if(!Persist_ok || Persist_alarm_cache==(int16_t)reason) return;
  if(Persist.putUChar("alarm",reason)) Persist_alarm_cache=reason;
  else DBG dbgLog(LOG_ERR,"[ADDONS] !!! NVS write (alarm=%d) failed\n",(int)reason);
}


void START_Alarm(uint8_t reason){
  Alarm.trip(reason);
  digitalWrite(ALARM_PIN, HIGH);
  DBG dbgLog(LOG_ERR,"[ADDONS] !!! Alarm latched (error %d) - acknowledge on web page or LCD\n",(int)Alarm.reason);
  Persist_alarm(Alarm.reason);   // survives a power cycle until acknowledged
}

// Human acknowledged the alarm (web "Acknowledge alarm" / LCD "Ack!")
//
void ACK_Alarm(){
  if(!Alarm.latched) return;
  DBG dbgLog(LOG_INFO,"[ADDONS] Alarm (error %d) acknowledged\n",(int)Alarm.reason);
  Alarm.acknowledge();
  digitalWrite(ALARM_PIN, LOW);
  Persist_alarm(0);
}


// Put all heater relays and the alarm into a known OFF state. Called first thing in setup().
//
void Setup_Outputs_Safe(){
  // ESP32 core 3.x ignores digitalWrite() before pinMode(); the output latch resets to 0, so pins come up LOW.
  pinMode(EMR_RELAY_PIN, OUTPUT);
  digitalWrite(EMR_RELAY_PIN, LOW);
  pinMode(SSR1_RELAY_PIN, OUTPUT);
  digitalWrite(SSR1_RELAY_PIN, LOW);
#ifdef SSR2_RELAY_PIN
  pinMode(SSR2_RELAY_PIN, OUTPUT);
  digitalWrite(SSR2_RELAY_PIN, LOW);
#endif
  pinMode(ALARM_PIN, OUTPUT);
  digitalWrite(ALARM_PIN, LOW);
  pinMode(HEARTBEAT_PIN, OUTPUT);
  digitalWrite(HEARTBEAT_PIN, LOW);
  SSR_On=false;
  EMR_On=false;
  // Thermocouple chip selects inactive (HIGH) from the start - setup otherwise reaches them only after WiFi
  pinMode(MAXCS1, OUTPUT);
  digitalWrite(MAXCS1, HIGH);
#ifdef MAXCS2
  pinMode(MAXCS2, OUTPUT);
  digitalWrite(MAXCS2, HIGH);
#endif
}


void Setup_Addons(){
  pinMode(EMR_RELAY_PIN, OUTPUT);
  pinMode(SSR1_RELAY_PIN, OUTPUT);
#ifdef SSR2_RELAY_PIN
    pinMode(SSR2_RELAY_PIN, OUTPUT);
#endif

  pinMode(ALARM_PIN, OUTPUT);
  pinMode(HEARTBEAT_PIN, OUTPUT);

  SSR_On=false;
#ifdef TC_CHIP_MAX31856
  ESP32_SPI->begin(HSPI_SCK, HSPI_MISO, HSPI_MOSI, -1);
  MAX31856_setup(MAXCS1, TC_A_TYPE);
  DBG dbgLog(LOG_INFO,"[ADDONS] MAX31856 ThermocoupleA: type %c, %d Hz rejection\n", TC_A_TYPE, TC_MAINS_HZ);
#ifdef MAXCS2
  MAX31856_setup(MAXCS2, TC_B_TYPE);
  DBG dbgLog(LOG_INFO,"[ADDONS] MAX31856 ThermocoupleB: type %c\n", TC_B_TYPE);
#endif
#else
  ThermocoupleA.begin(ESP32_SPI);
#ifdef MAXCS2
  ThermocoupleB.begin(ESP32_SPI);
#endif
#endif
#ifdef ENERGY_MON_PIN
  pinMode(ENERGY_MON_PIN, INPUT);
  analogSetPinAttenuation(ENERGY_MON_PIN, ADC_11db);   // 0-~3.1 V
  xTaskCreatePinnedToCore(
              Power_Loop,      /* Task function. */
              "Power_metter",  /* String with name of task. */
              8192,            /* Stack size in bytes. */
              NULL,            /* Parameter passed as input of the task */
              2,               /* Priority of the task. */
              NULL,1);         /* Task handle. */
              
#endif
}
