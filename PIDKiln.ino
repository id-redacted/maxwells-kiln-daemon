/*
** PIDKiln v1.5 - high temperature kiln PID controller for ESP32
**
** Copyright (C) 2019-2025 - Adrian Siemieniak
**
** This program is free software; you can redistribute it and/or
** modify it under the terms of the GNU General Public License
** as published by the Free Software Foundation; either version 2
** of the License.
**
** This program is distributed in the hope that it will be useful,
** but WITHOUT ANY WARRANTY; without even the implied warranty of
** MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
** GNU General Public License for more details.
**
** You should have received a copy of the GNU General Public License
** along with this program; if not, write to the Free Software
** Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA  02110-1301, USA.
**
************
**
** Some coding convention - used functions are in separate files, depending on what they do. So LCD stuff to LCD, HTTP/WWW to HTTP, rotary to INPUT etc. 
** All variables beeing global are written with capital leter on start of each word (or at least they should be). All definitions are all capital letters.
**
*/
#include <WiFi.h>
#include <WiFiClient.h>
#include <WiFiUdp.h>
#include <FS.h>   // Include the SPIFFS library
#include <SPIFFS.h>
#include <ESPAsyncWebServer.h>
#include <rtc_wdt.h>
#include <esp_task_wdt.h>

#include "PIDKiln.h"

/* 
** Static, editable parameters. Some of them, can be replaces with PIDKiln preferences.
** Please set them up before uploading.
*/
// TEMPLATE_PLACEHOLDER ('~') must be set for the ESPAsyncWebServer library build, not here - see platformio.ini.
// Defining it in the sketch only hid a wrong library setting; PIDKiln_http.ino now static_asserts it.

// If you have Wrover with PSRAM
#define MALLOC ps_malloc
#define REALLOC ps_realloc

// if you have Wroom without it
//#define MALLOC malloc
//#define REALLOC realloc

#define DEBUG true
//#define DEBUG false


// Close cleanly file and delete file from SPIFFS
//
boolean delete_file(File &newFile){
char filename[32];
 if(newFile){
    strcpy(filename,newFile.name());
    DBG dbgLog(LOG_DEBUG,"[MAIN] Deleting uploaded file: \"%s\"\n",filename);
    newFile.flush();
    newFile.close();
    if(SPIFFS.remove(filename)){
      DBG dbgLog(LOG_DEBUG,"[MAIN] Deleted!");
    }
    Generate_INDEX(); // Just in case user wanted to overwrite existing file
    return true;
 }else return false;
}


// Function check is uploaded file has only ASCII characters - this to be modified in future, perhaps to even narrowed down.
// Currently excluded are non printable characters, except new line and [] brackets. [] are excluded mostly for testing purpose.
// This way it should be faster then traversing char array
boolean check_valid_chars(byte a){
  if(a==0 || a==9 || a==95) return true; // end of file, tab, _
  if(a==10 || a==13) return true; // new line - Line Feed, Carriage Return
  if(a>=32 && a<=90) return true; // All basic characters, capital letters and numbers
  if(a>=97 && a<=122) return true; // small letters
  DBG Serial.print("[MAIN]  Faulty character ->");
  DBG Serial.print(a,DEC);
  DBG Serial.print(" ");
  DBG Serial.write(a);
  DBG Serial.println();
  return false;
}


// Check filename if it has only letters, numbers and . _ characters - other are not allowed for easy parsing and transfering
//
boolean valid_filename(char *file){
char c;
  while (c = *file++){
    if(strchr(allowed_chars_in_filename,c)) continue; // if every letter is on allowed list - we are good to go
    else return false;
  }
  return true;
}


// Main setup that invokes other subsetups to initialize other modules
//
void setup() {
  char msg[MAX_CHARS_PL];

  // Drive all heater/alarm outputs LOW before anything else (WiFi connect, SPIFFS mount etc. can take seconds).
  // External pull-down resistors are still required to cover the reset/boot window before this line runs.
  Setup_Outputs_Safe();
  LCD_mutex=xSemaphoreCreateRecursiveMutex();       // before any task that draws or touches program data starts
  Program_mutex=xSemaphoreCreateRecursiveMutex();

// Task watchdog: idle tasks are unsubscribed (so a hung Webserver/AsyncTCP does not reset the device and ruin
// a firing), but the watchdog itself stays enabled with panic/reset. Program_Loop() subscribes itself in its task,
// so a hung control loop resets the ESP32 instead of leaving the heater relay frozen ON.
  esp_task_wdt_config_t config = {
    .timeout_ms = CONTROL_WDT_TIMEOUT_MS,
    .idle_core_mask = 0,         // do not watch idle tasks
    .trigger_panic = true,       // panic (and reset) if a subscribed task stops feeding the watchdog
  };
  if(esp_task_wdt_reconfigure(&config)==ESP_ERR_INVALID_STATE) esp_task_wdt_init(&config);  // TWDT not started by core config - start it
  rtc_wdt_protect_off();
  rtc_wdt_disable();
  disableCore0WDT();
  disableCore1WDT();

  // Initialize prefs array with default values
  Setup_prefs();

  // Serial port for debugging purposes
  initSerial();

  // A running program is NEVER resumed after a reset or power loss. Latch the alarm if: an alarm was still latched
  // (persisted - original reason), the reset was abnormal (watchdog/panic/brownout), or the persisted "firing" flag
  // shows a firing was cut short (plain power loss is ESP_RST_POWERON - indistinguishable without the flag).
  Persist_begin();
  esp_reset_reason_t rst=esp_reset_reason();
  bool abnormal=(rst==ESP_RST_TASK_WDT || rst==ESP_RST_INT_WDT || rst==ESP_RST_WDT || rst==ESP_RST_PANIC || rst==ESP_RST_BROWNOUT);
  bool was_firing=Persist_get_firing();
  uint8_t boot_alarm=boot_alarm_reason(was_firing, Persist_get_alarm(), abnormal);
  if(abnormal) DBG dbgLog(LOG_ERR,"[MAIN] !!! Abnormal reset (reason %d) - any running program was stopped, heater outputs are OFF\n",(int)rst);
  if(was_firing) DBG dbgLog(LOG_ERR,"[MAIN] !!! A firing was in progress when the controller last stopped (reset reason %d) - it is NOT resumed\n",(int)rst);
  if(boot_alarm) START_Alarm(boot_alarm);   // a human has to look and acknowledge
  Persist_firing(false);                    // the alarm (persisted until acknowledged) now carries it

  // Initialize SPIFFS
  if (!SPIFFS.begin(FORMAT_SPIFFS_IF_FAILED)) {
    DBG dbgLog(LOG_DEBUG,"[MAIN] An Error has occurred while mounting SPIFFS\n");
    return;
  }

  // Load all preferences from disk
  Load_prefs();
  
  // Setup function for LCD display from PIDKiln_LCD.ino
  Setup_LCD();

  // Setup input devices
  Setup_Input();
  
  DBG dbgLog(LOG_DEBUG,"WiFi mode: %d, Retry count: %d, is wifi enabled: %d\n",Prefs[PRF_WIFI_MODE].value.uint8,Prefs[PRF_WIFI_RETRY_CNT].value.uint8,Prefs[PRF_WIFI_SSID].type);
  
  // Connect to WiFi if enabled
  if(Prefs[PRF_WIFI_MODE].value.uint8){ // If we want to have WiFi
    strcpy(msg,"connecting WiFi..");
    load_msg(msg);
    if(Setup_WiFi()){    // !!! Wifi connection FAILED
      DBG dbgLog(LOG_ERR,"[MAIN] WiFi connection failed\n");
      strcpy(msg," WiFi con. failed");
      load_msg(msg);
    }else{
      IPAddress lips;
     
      Return_Current_IP(lips); 
      DBG Serial.println(lips); // Print ESP32 Local IP Address
      
      sprintf(msg," IP: %s",lips.toString().c_str());
      load_msg(msg);
    }
  }else{
    // If we don't have Internet - assume there is no time set
    Setup_start_date(); // in PIDKiln_net
    Disable_WiFi();
    strcpy(msg,"   -- Started! --");
    load_msg(msg);
  }

  // (re)generate programs index file /programs/index.html
  Generate_INDEX();

  // Loads logs index
  Load_LOGS_Dir();
  
  // Clean logs (if neede) on start - this will also call logs index generator
  Clean_LOGS();

  // Generate log index after cleanup
  Generate_LOGS_INDEX();

  // Setup all sensors/relays - BEFORE the control task starts reading them
  Setup_Addons();

  // Setup program module (starts the control task and the 1 Hz timer)
  Program_Setup();
}


// Just a tiny loop - to be deleted ;)
//
void loop() {
  vTaskDelete(NULL);
}
