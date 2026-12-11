/*
** Preferences read/write routines
**
*/


// Allowed range of a numeric preference. Safety-relevant ones are narrowed; the rest get their type's range.
// Out-of-range or unparsable values are REJECTED (previous value kept, logged) - never wrapped or turned into 0.
//
void Pref_limits(uint16_t a, double *lo, double *hi){
  switch(Prefs[a].type){
    case UINT8:  *lo=0; *hi=255; break;
    case UINT16: *lo=0; *hi=65535; break;
    case INT16:  *lo=-32768; *hi=32767; break;
    case INT32:  *lo=-2147483647.0; *hi=2147483647.0; break;
    default:     *lo=-1e9; *hi=1e9;
  }
  switch(a){
    case PRF_WIFI_MODE:          *lo=0; *hi=3; break;
    case PRF_HTTP_JS_LOCAL:      *lo=0; *hi=1; break;
    case PRF_GMT_OFFSET:         *lo=-43200; *hi=50400; break;
    case PRF_DAYLIGHT_OFFSET:    *lo=-7200; *hi=7200; break;
    case PRF_PID_WINDOW:         *lo=1000; *hi=65535; break;      // ms
    case PRF_PID_KP: case PRF_PID_KI: case PRF_PID_KD: *lo=0; *hi=100000; break;
    case PRF_PID_POE:            *lo=0; *hi=1; break;
    case PRF_PID_TEMP_THRESHOLD: *lo=-1; *hi=500; break;           // -1 = off
    case PRF_LOG_WINDOW:         *lo=0; *hi=3600; break;
    case PRF_LOG_LIMIT:          *lo=0; *hi=1000; break;           // 0 = unlimited
    case PRF_MIN_TEMP:           *lo=0; *hi=100; break;
    case PRF_MAX_TEMP:           *lo=100; *hi=1350; break;         // C
    case PRF_MAX_HOUSING_TEMP:   *lo=20; *hi=300; break;
    case PRF_THERMAL_RUN:        *lo=0; *hi=240; break;            // minutes, 0 = off
    case PRF_ERROR_GRACE_COUNT:  *lo=0; *hi=20; break;
    case PRF_CT_ON_MIN:          *lo=0; *hi=100; break;            // A
    default: break;
  }
}


// Find and change item in preferences. False (value unchanged, logged) for an unknown name, a value that doesn't
// parse, or a value out of range.
//
boolean Change_prefs_value(String item, String value){
  for(uint16_t a=0; a<PRF_end; a++){
    if(!item.equalsIgnoreCase(String(PrefsName[a]))) continue;   // not this one
    if(Prefs[a].type==STRING){
      if(Prefs[a].value.str){
        free(Prefs[a].value.str);
        Prefs[a].value.str=NULL;
      }
      Prefs[a].value.str=strdup(value.c_str());
      DBG dbgLog(LOG_DEBUG,"[PREFS]  -> For %s saved STRING item value:%s type:%d\n",PrefsName[a],Prefs[a].value.str,(int)Prefs[a].type);
      return true;
    }
    double v, lo, hi;
    long n;
    if(Prefs[a].type==VFLOAT){
      if(!parse_float_strict(value.c_str(),&v)) v=NAN;
    }else{
      v = parse_int_strict(value.c_str(),&n) ? (double)n : NAN;
    }
    Pref_limits(a,&lo,&hi);
    if(!(v>=lo && v<=hi)){   // NaN fails too
      DBG dbgLog(LOG_ERR,"[PREFS] !!! %s = '%s' rejected (must be a number %.0f..%.0f) - keeping previous value\n",PrefsName[a],value.c_str(),lo,hi);
      return false;
    }
    switch(Prefs[a].type){
      case UINT8:  Prefs[a].value.uint8=(uint8_t)v; break;
      case UINT16: Prefs[a].value.uint16=(uint16_t)v; break;
      case INT16:  Prefs[a].value.int16=(int16_t)v; break;
      case INT32:  Prefs[a].value.int32=(int32_t)v; break;
      case VFLOAT: Prefs[a].value.vfloat=v; break;
      default: return false;
    }
    DBG dbgLog(LOG_DEBUG,"[PREFS]  -> %s = %s (type %d)\n",PrefsName[a],value.c_str(),(int)Prefs[a].type);
    return true;
  }
  DBG dbgLog(LOG_ERR,"[PREFS] !!! Unknown preference '%s' - ignored (typo?)\n",item.c_str());
  return false;
}


// Save prefs to file
//
void Save_prefs(){
File prf;

  DBG dbgLog(LOG_INFO,"[PREFS] Writing prefs to file");
  // Write a temp file and rename it, so a full SPIFFS or a reset mid-write can't leave a truncated pidkiln.conf
  String tmpname=String(PREFS_FILE)+".new";
  if(prf=SPIFFS.open(tmpname.c_str(),"w")){
    for(uint16_t a=1; a<PRF_end; a++){
      if(Prefs[a].type==STRING){
        prf.printf("%s = %s\n",PrefsName[a],Prefs[a].value.str);
      }else if(Prefs[a].type==UINT8){
        prf.printf("%s = %d\n",PrefsName[a],Prefs[a].value.uint8);
      }else if(Prefs[a].type==UINT16){
        prf.printf("%s = %d\n",PrefsName[a],Prefs[a].value.uint16);
      }else if(Prefs[a].type==INT16){
        prf.printf("%s = %d\n",PrefsName[a],Prefs[a].value.int16);
      }else if(Prefs[a].type==INT32){
        prf.printf("%s = %d\n",PrefsName[a],Prefs[a].value.int32);
      }else if(Prefs[a].type==VFLOAT){
        prf.printf("%s = %.2f\n",PrefsName[a],Prefs[a].value.vfloat);
      }
    }
    prf.flush();
    bool ok=prf.size()>0;
    prf.close();
    if(ok){
      SPIFFS.remove(PREFS_FILE);
      if(!SPIFFS.rename(tmpname.c_str(),PREFS_FILE)) DBG dbgLog(LOG_ERR,"[PREFS] !!! Could not rename %s\n",tmpname.c_str());
    }else{
      SPIFFS.remove(tmpname.c_str());
      DBG dbgLog(LOG_ERR,"[PREFS] !!! Writing prefs failed (SPIFFS full?) - %s left unchanged\n",PREFS_FILE);
    }
  }
}


// Read prefs from file
//
void Load_prefs(){
File prf;
String line;
char key[40], val[128];

  DBG dbgLog(LOG_INFO,"[PREFS] Loading prefs from file");
  if(prf=SPIFFS.open(PREFS_FILE,"r")){
    while(prf.available()){
      line=prf.readStringUntil('\n');
      // "Key = value  # comment" - split_conf_line (src/kiln, tested). Blank values and comments are skipped.
      if(split_conf_line(line.c_str(),key,sizeof(key),val,sizeof(val))) Change_prefs_value(String(key),String(val));
    }
    prf.close();
  }else DBG dbgLog(LOG_ERR,"[PREFS] !!! Could not open %s - using built-in defaults\n",PREFS_FILE);

    // For debuging only
    DBG dbgLog(LOG_DEBUG,"[PREFS] -=-=-= PREFS DISPLAY =-=-=-");
    for(uint16_t a=0; a<PRF_end; a++){
      if(Prefs[a].type==STRING) DBG dbgLog(LOG_DEBUG,"[PREFS] %d) '%s' = '%s'\t%d\n",a,PrefsName[a],Prefs[a].value.str,(int)Prefs[a].type);
      if(Prefs[a].type==UINT8) DBG dbgLog(LOG_DEBUG,"[PREFS] %d) '%s' = '%d'\t%d\n",a,PrefsName[a],Prefs[a].value.uint8,(int)Prefs[a].type);
      if(Prefs[a].type==UINT16) DBG dbgLog(LOG_DEBUG,"[PREFS] %d) '%s' = '%d'\t%d\n",a,PrefsName[a],Prefs[a].value.uint16,(int)Prefs[a].type);
      if(Prefs[a].type==INT16) DBG dbgLog(LOG_DEBUG,"[PREFS] %d) '%s' = '%d'\t%d\n",a,PrefsName[a],Prefs[a].value.int16,(int)Prefs[a].type);
      if(Prefs[a].type==INT32) DBG dbgLog(LOG_DEBUG,"[PREFS] %d) '%s' = '%d'\t%d\n",a,PrefsName[a],(int)Prefs[a].value.int32,(int)Prefs[a].type);
    }
}


// This function is called whenever user changes preferences - perhaps we want to do something after that?
//
void Prefs_updated_hook(){

  // We have running program - update PID parameters
  if(program_is_active(Program_run_state)){
    KilnPID.SetTunings(Prefs[PRF_PID_KP].value.vfloat,Prefs[PRF_PID_KI].value.vfloat,Prefs[PRF_PID_KD].value.vfloat); // set actual PID parameters
  }
}

/* 
** Setup preferences for PIDKiln
**
*/
void Setup_prefs(void){
char tmp[30];

  // Fill the preferences with default values - if there is such a need
  // DBG dbgLog(LOG_INFO,"[PREFS] Preference initialization");
  for(uint16_t a=1; a<PRF_end; a++)
    switch(a){
      case PRF_WIFI_SSID:
        Prefs[PRF_WIFI_SSID].type=STRING;
        Prefs[PRF_WIFI_SSID].value.str=strdup("");
        break;
      case PRF_WIFI_PASS:
        Prefs[PRF_WIFI_PASS].type=STRING;
        Prefs[PRF_WIFI_PASS].value.str=strdup("");
        break;
      case PRF_WIFI_MODE:
        Prefs[PRF_WIFI_MODE].type=UINT8;
        Prefs[PRF_WIFI_MODE].value.uint8=1;
        break;
      case PRF_WIFI_RETRY_CNT:
        Prefs[PRF_WIFI_RETRY_CNT].type=UINT8;
        Prefs[PRF_WIFI_RETRY_CNT].value.uint8=6;
        break;

      case PRF_HTTP_JS_LOCAL:
        Prefs[PRF_HTTP_JS_LOCAL].type=UINT8;
        Prefs[PRF_HTTP_JS_LOCAL].value.uint8=0;
        break;

      case PRF_AUTH_USER:
        Prefs[PRF_AUTH_USER].type=STRING;
        Prefs[PRF_AUTH_USER].value.str=strdup("admin");
        break;
      case PRF_AUTH_PASS:
        Prefs[PRF_AUTH_PASS].type=STRING;
        Prefs[PRF_AUTH_PASS].value.str=strdup("hotashell");
        break;

      case PRF_NTPSERVER1:
        Prefs[PRF_NTPSERVER1].type=STRING;
        Prefs[PRF_NTPSERVER1].value.str=strdup("pool.ntp.org");
        break;
      case PRF_NTPSERVER2:
        Prefs[PRF_NTPSERVER2].type=STRING;
        Prefs[PRF_NTPSERVER2].value.str=strdup("");
        break;
      case PRF_NTPSERVER3:
        Prefs[PRF_NTPSERVER3].type=STRING;
        Prefs[PRF_NTPSERVER3].value.str=strdup("");
        break;
      case PRF_GMT_OFFSET:
        Prefs[PRF_GMT_OFFSET].type=INT32;
        Prefs[PRF_GMT_OFFSET].value.int32=0;
        break;
      case PRF_DAYLIGHT_OFFSET:
        Prefs[PRF_DAYLIGHT_OFFSET].type=INT16;
        Prefs[PRF_DAYLIGHT_OFFSET].value.int16=0;
        break;
      case PRF_INIT_DATE:
        Prefs[PRF_INIT_DATE].type=STRING;
        Prefs[PRF_INIT_DATE].value.str=strdup("2021-11-18");
        break;
      case PRF_INIT_TIME:
        Prefs[PRF_INIT_TIME].type=STRING;
        Prefs[PRF_INIT_TIME].value.str=strdup("00:00:00");
        break;

      case PRF_PID_WINDOW:  // time-proportioning window (ms). Long for contactors: each window is at most one close/open cycle
        Prefs[PRF_PID_WINDOW].type=UINT16;
        Prefs[PRF_PID_WINDOW].value.uint16=30000;   // was 5000 (SSR). Max 65535 (uint16)
        break;
      case PRF_PID_KP:
        Prefs[PRF_PID_KP].type=VFLOAT;
        Prefs[PRF_PID_KP].value.vfloat=120;   // PID output is in ms of the window: gains scaled x6 with the 5s->30s window (upstream conf: 20)
        break;
      case PRF_PID_KI:
        Prefs[PRF_PID_KI].type=VFLOAT;
        Prefs[PRF_PID_KI].value.vfloat=1.2;   // upstream 0.2 x6
        break;
      case PRF_PID_KD:
        Prefs[PRF_PID_KD].type=VFLOAT;
        Prefs[PRF_PID_KD].value.vfloat=0.6;   // upstream 0.1 x6
        break;
      case PRF_PID_POE:   // it's actually boolean - but I did not want to create additional type - if we use  Proportional on Error (true) or Proportional on Measurement (false)
        Prefs[PRF_PID_POE].type=UINT8;
        Prefs[PRF_PID_POE].value.uint8=0;
        break;
      case PRF_PID_TEMP_THRESHOLD:  // allowed difference in temperature between set and current when controller will go in dwell mode
        Prefs[PRF_PID_TEMP_THRESHOLD].type=INT16;
        Prefs[PRF_PID_TEMP_THRESHOLD].value.int16=-1;
        break;

      case PRF_LOG_WINDOW:
        Prefs[PRF_LOG_WINDOW].type=UINT16;
        Prefs[PRF_LOG_WINDOW].value.uint16=30;
        break;
      case PRF_LOG_LIMIT:
        Prefs[PRF_LOG_LIMIT].type=UINT16;
        Prefs[PRF_LOG_LIMIT].value.uint16=40;
        break;

      case PRF_MIN_TEMP:
        Prefs[PRF_MIN_TEMP].type=UINT8;
        Prefs[PRF_MIN_TEMP].value.uint8=10;
        break;
      case PRF_MAX_TEMP:
        Prefs[PRF_MAX_TEMP].type=UINT16;
        Prefs[PRF_MAX_TEMP].value.uint16=1260;   // stoneware cone 5/6 + margin; upstream 1350 is only the MAX31855 type-K limit
        break;
      case PRF_MAX_HOUSING_TEMP:
        Prefs[PRF_MAX_HOUSING_TEMP].type=UINT16;
        Prefs[PRF_MAX_HOUSING_TEMP].value.uint16=130;
        break;
      case PRF_THERMAL_RUN:
        Prefs[PRF_THERMAL_RUN].type=UINT16;
        Prefs[PRF_THERMAL_RUN].value.uint16=20;  // minutes, 0 = disabled. See data/etc/pidkiln.conf for how to pick a value
        break;
      case PRF_ALARM_TIMEOUT:
        Prefs[PRF_ALARM_TIMEOUT].type=UINT16;
        Prefs[PRF_ALARM_TIMEOUT].value.uint16=0;   // UNUSED since the alarm latches until acknowledged - kept so old pidkiln.conf files still load
        break;
      case PRF_ERROR_GRACE_COUNT:
        Prefs[PRF_ERROR_GRACE_COUNT].type=UINT8;
        Prefs[PRF_ERROR_GRACE_COUNT].value.uint8=0;
        break;
      case PRF_CT_ON_MIN:   // A - warn if heater current is below this while ON (failed element). 0 = no warning
        Prefs[PRF_CT_ON_MIN].type=VFLOAT;
        Prefs[PRF_CT_ON_MIN].value.vfloat=22.0;   // ~80% of a 28 A kiln - set from your own measurement, see pidkiln.conf
        break;

      case PRF_DBG_SERIAL:
        Prefs[PRF_DBG_SERIAL].type=UINT8;
        Prefs[PRF_DBG_SERIAL].value.uint8=1;
        break;
      case PRF_DBG_SYSLOG:
        Prefs[PRF_DBG_SYSLOG].type=UINT8;
        Prefs[PRF_DBG_SYSLOG].value.uint8=0;
        break;
      case PRF_SYSLOG_SRV:
        Prefs[PRF_SYSLOG_SRV].type=STRING;
        Prefs[PRF_SYSLOG_SRV].value.str=strdup("");
        break;
      case PRF_SYSLOG_PORT:
        Prefs[PRF_SYSLOG_PORT].type=UINT16;
        Prefs[PRF_SYSLOG_PORT].value.uint16=0;
        break;

      default:
        break;
    }
}
