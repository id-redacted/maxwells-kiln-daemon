/*
** Function for relays (SSR, EMR) and temperature sensors
**
*/
#include <MAX31855.h>

// Initialize SPI and MAX31855
SPIClass *ESP32_SPI = new SPIClass(HSPI);
MAX31855 ThermocoupleA(MAXCS1);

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
#ifdef MAXCS2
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
  uint32_t t0=micros();
  while(micros()-t0 < 2*1000000UL/MAINS_HZ) acc.add(analogReadMilliVolts(ENERGY_MON_PIN));   // 2 whole mains cycles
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
void START_Alarm(uint8_t reason){
  Alarm.trip(reason);
  digitalWrite(ALARM_PIN, HIGH);
  DBG dbgLog(LOG_ERR,"[ADDONS] !!! Alarm latched (error %d) - acknowledge on web page or LCD\n",(int)Alarm.reason);
}

// Human acknowledged the alarm (web "Acknowledge alarm" / LCD "Ack!")
//
void ACK_Alarm(){
  if(!Alarm.latched) return;
  DBG dbgLog(LOG_INFO,"[ADDONS] Alarm (error %d) acknowledged\n",(int)Alarm.reason);
  Alarm.acknowledge();
  digitalWrite(ALARM_PIN, LOW);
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
  ThermocoupleA.begin(ESP32_SPI);
#ifdef MAXCS2
  ThermocoupleB.begin(ESP32_SPI);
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
