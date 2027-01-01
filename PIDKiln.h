#include <PID_v1.h>
#include <Syslog.h>

// Plain C++ core (state/error enums, safety logic) - shared with the native unit tests in test/
#include "src/kiln/kiln_types.h"
#include "src/kiln/kiln_safety.h"
#include "src/kiln/kiln_config.h"
#include "src/kiln/kiln_control.h"
#include "src/kiln/kiln_program.h"

/* 
** Some definitions - usually you should not edit this, but you may want to
*/
#define ENCODER0_PINA    34
#define ENCODER0_PINB    35
#define ENCODER0_BUTTON  32
#define ENCODER_BUTTON_DELAY 150  // 150ms between button press readout
#define ENCODER_ROTATE_DELAY 120  // 120ms between rotate readout
const uint16_t Long_Press=400; // long press button takes about 0,9 second

const int MAX_Prog_File_Size=10240;  // maximum file size (bytes) that can be uploaded as program, this limit is also defined in JS script (js/program.js)

/*
** Relays and thermocouple defs. and other addons
**
*/

#define EMR_RELAY_PIN 21
#define SSR1_RELAY_PIN 19
// Shortest ON or OFF period of the heater output (ms). A mechanical contactor needs ~20-50 ms to pull in and should
// not be pulsed for a few ms (chatter, arcing). PID outputs below this give no pulse; OFF gaps below it are skipped.
// Set 0 only if SSR1 drives an SSR directly.
#define RELAY_MIN_PULSE_MS 1000
//#define SSR2_RELAY_PIN 22   // if you want to use additional SSR for second heater, uncoment this

// Thermocouple converters on HSPI (MOSI-13, MISO-12, CLK-14). A = kiln, B = housing (optional).
#define MAXCS1  27    // CS of thermocouple A (kiln)
#ifndef NO_HOUSING_TC
#define MAXCS2  15    // CS of thermocouple B (housing) - comment out if no second thermocouple
#endif
#define HSPI_SCK  14
#define HSPI_MISO 12  // strapping pin - see CLAUDE.md
#define HSPI_MOSI 13

// MAX31856 (default): thermocouple type set here, fault register, mains-frequency rejection, open-circuit detection.
// Comment TC_CHIP_MAX31856 out for the legacy MAX31855 boards (type K only, fixed by the chip).
#ifndef TC_LEGACY_MAX31855
#define TC_CHIP_MAX31856
#endif
// Thermocouple TYPE - must match the probe. A wrong type gives a WRONG TEMPERATURE with no error: a type N probe read
// as type K shows ~135 C too LOW at 1200 C, and the kiln overfires. Check the probe label/wire colours.
// Compile-time on purpose: it can't be changed by a config file or the web page. Logged at boot and in every firing log.
#define TC_A_TYPE 'K'   // kiln:    'K' or 'N' (or 'S'/'R' for platinum probes)
#define TC_B_TYPE 'K'   // housing
#define TC_MAINS_HZ 60  // 60 or 50 - the MAX31856 notch filter
static_assert(tc_type_code(TC_A_TYPE)!=0xFF && tc_type_code(TC_B_TYPE)!=0xFF, "TC_A_TYPE / TC_B_TYPE must be a thermocouple type letter");
static_assert(TC_MAINS_HZ==50 || TC_MAINS_HZ==60, "TC_MAINS_HZ must be 50 or 60");

// Current transformer (CT clamp, e.g. SCT-013-030/-050, voltage output) on ONE heater leg, biased to mid-supply
// (~1.65 V) by a divider + capacitor. Used for the welded-contactor / low-current checks and energy logging.
// GPIO33 = ADC1 (works with WiFi on). Without a CT and bias circuit the pin floats and the "current while OFF" check
// will (correctly) refuse to trust it - comment ENERGY_MON_PIN out only if there is no CT at all.
#ifndef NO_CT
#define ENERGY_MON_PIN 33
#endif
#define CT_AMPS_PER_VOLT 30.0   // A per V RMS of your CT (SCT-013-030: 30, SCT-013-050: 50)
#define MAINS_HZ 60             // the CT is sampled over 2 whole mains cycles
#define MAINS_VOLTAGE 240       // for energy logging only
#define CT_PERIOD_MS 500        // one current measurement every 500 ms
#define CT_OFF_MAX_A 2.0        // more than this while commanded OFF = welded contactor -> abort/alarm. Not a pref on purpose.
#define CT_SETTLE_MS 500        // ignore readings this close to an output change (contactor travel, measurement window)
#define CT_CONFIRM 3            // readings in a row before acting

#define ALARM_PIN 26        // HIGH while the alarm is latched (any abort, abnormal reset) - until a human acknowledges it

// Heartbeat for the EXTERNAL hardware watchdog (retriggerable monostable / charge pump) whose relay is in series
// with the safety contactor coil. Toggles at 10 Hz only while a program is active and the control loop is running;
// LOW otherwise. GPIO25: free, output-capable, not a strapping pin. Needs a pull-down like the relay pins.
#define HEARTBEAT_PIN 25
#define HEARTBEAT_HALF_PERIOD_MS 50

// BENCH TEST ONLY - never in firmware that drives a kiln. If defined, the control loop hangs (spins forever without
// feeding anything) after a program has been active for this many seconds, to test the heartbeat watchdog and the
// task watchdog: uncomment here (or add -DBENCH_TEST_HANG_AFTER_S=60 to build_flags) for a bench build.
//#define BENCH_TEST_HANG_AFTER_S 60
#ifdef BENCH_TEST_HANG_AFTER_S
#warning "BENCH_TEST_HANG_AFTER_S is defined - this firmware deliberately hangs the control loop. Bench use only."
#endif
AlarmLatch Alarm;           // alarm latch - see src/kiln/kiln_safety.h

/*
** Control task scheduling and watchdog
**
** The control loop (temperature readout, PID, relays, safety checks) runs on core 1 at a priority above
** the network/UI tasks. WiFi and the network stack run on core 0. For full separation also build
** AsyncTCP with -DCONFIG_ASYNC_TCP_RUNNING_CORE=0 (its default lets it run on either core).
**
** Only the control task is subscribed to the task watchdog. If it stops running for CONTROL_WDT_TIMEOUT_MS
** the ESP32 panics and resets. After a reset no program is running, so outputs are driven LOW (heating off).
** A hung web server / AsyncTCP is NOT watched, so it cannot reset the device during a firing.
*/
#define CONTROL_TASK_CORE      1
#define CONTROL_TASK_PRIORITY  12     // above Input_loop (1), Power_metter (2) and AsyncTCP (3 in me-no-dev, 10 in ESP32Async fork)
#define CONTROL_WDT_TIMEOUT_MS 10000  // 10s - control loop normally feeds it every ~10ms

/*
** Temperature, PID and probes variables/definitions
*/
// Temperature & PID variables
double int_temp=20, kiln_temp=20, case_temp=20;
double set_temp, pid_out;
float temp_incr=0;
RelayWindow HeaterWindow;   // time-proportioned heater output - see src/kiln/kiln_safety.h
Heartbeat ControlHeartbeat; // external watchdog heartbeat - see src/kiln/kiln_safety.h
#define PID_WINDOW_DIVIDER 1

//Specify the links and initial tuning parameters
PID KilnPID(&kiln_temp, &pid_out, &set_temp, 0, 0, 0, P_ON_E, DIRECT);

/*
** Global value of LCD screen/menu and menu position
**
*/
typedef enum {
  SCR_MAIN_VIEW,      // group of main screens showing running program
  SCR_MENU,           // menu
  SCR_PROGRAM_LIST,   // list of all programs
  SCR_PROGRAM_SHOW,   // showing program content
  SCR_PROGRAM_DELETE, // deleting program
  SCR_PROGRAM_FULL,   // step by step program display
  SCR_QUICK_PROGRAM,  // set manually desire, single program step
  SCR_ABOUT,          // short info screen
  SCR_PREFERENCES,    // show current preferences
  SCR_OTHER           // some other screens like about that are stateless
} LCD_State_enum;

typedef enum { // different main screens
  MAIN_VIEW1,
  MAIN_VIEW2,
  MAIN_VIEW3,
  MAIN_end
} LCD_MAIN_View_enum;

typedef enum { // menu positions
  M_SCR_MAIN_VIEW,
  M_LIST_PROGRAMS,
  M_QUICK_PROGRAM,
  M_INFORMATIONS,
  M_PREFERENCES,
  M_CONNECT_WIFI,
  M_ABOUT,
  M_RESTART,
  M_END
} LCD_SCR_MENU_Item_enum;

LCD_State_enum LCD_State=SCR_MAIN_VIEW;          // global variable to keep track on where we are in LCD screen
LCD_MAIN_View_enum LCD_Main=MAIN_VIEW1;          // main screen has some views - where are we
LCD_SCR_MENU_Item_enum LCD_Menu=M_SCR_MAIN_VIEW; // menu items

const char *Menu_Names[] = {"1) Main view", "2) List programs", "3) Quick program", "4) Information", "5) Preferences", "6) Reconnect WiFi", "7) About", "8) Restart"};

typedef enum { // program menu positions
  P_EXIT,
  P_SHOW,
  P_LOAD,
  P_DELETE,
  P_end
} LCD_PSCR_MENU_Item_enum;

const char *Prog_Menu_Names[] = {"Exit","Show","Load","Del."};
const uint8_t Prog_Menu_Size=4;

#define SCREEN_W 128   // LCD screen width and height
#define SCREEN_H 64
#define MAX_CHARS_PL SCREEN_W/3  // char can have min. 3 points on screen

const uint8_t SCR_MENU_LINES=5;   // how many menu lines should be print
const uint8_t SCR_MENU_SPACE=2;   // pixels spaces between lines
const uint8_t SCR_MENU_MIDDLE=3;  // middle of the menu, where choosing will be possible

/*
** Kiln program variables
**
*/
// struct PROGRAM (temp, togo, dwell) is in src/kiln/kiln_program.h
// maxinum number of program lines (this goes to memory - so be careful)
#define MAX_PRG_LENGTH 40

PROGRAM Program[MAX_PRG_LENGTH];  // We could use here malloc() but...
uint8_t Program_size=0;           // number of actual entries in Program
String Program_desc,Program_name; // First line of the selected program file - it's description

PROGRAM* Program_run;             // running program (made as copy of selected Program)
uint8_t Program_run_size=0;       // number of entries in running program (since elements count from 0 - this value is actually bigger by 1 then numbers of steps)
char *Program_run_desc=NULL,*Program_run_name=NULL;
time_t Program_run_start=0;       // date/time of started program
time_t Program_run_end=0;         // date/time when program ends - during program it's ETA
int Program_run_step=-1;          // at which step are we now... (has to be it - so we can give it -1)
uint16_t Program_start_temp=0;    // temperature on start of the program
double Program_peak_temp=0;       // highest kiln_temp during the program (underfire check at the end)
#define UNDERFIRE_TOLERANCE_C 15  // alarm if the program ends with the kiln never within this of its highest target
uint8_t Program_error=0;          // if program finished with errors - remember number
byte TempA_errors=0,TempB_errors=0; // how many temperature read errors we have skipped
volatile uint32_t TempA_last_ok_ms=0;
// Command queue: web/LCD -> Program_Loop (the only task that changes program state and drives the outputs)
#define CONTROL_QUEUE_LEN 16
QueueHandle_t Control_Queue=NULL;
TaskHandle_t Control_Task=NULL;
volatile uint8_t Pending_abort_err=0;     // set if an ABORT couldn't be queued (queue full) - the loop still acts on it
volatile bool Pending_end=false;          // same for END
boolean Control_Request(CONTROL_CMD cmd, uint8_t arg=0, uint16_t temp=0, uint16_t togo=0, uint16_t dwell=0);   // PIDKiln_program.ino

/*
** Cross-task locks (recursive mutexes, created first thing in setup()). Lock order: LCD_mutex, then Program_mutex.
**   LCD_mutex     - the U8g2 display buffer (input task draws menus, control loop redraws the main view, web screenshot)
**   Program_mutex - the staged program (Program[], Program_name/desc), the program list (Programs_DIR) and the
**                   run program (Program_run*). The control loop is the only writer of the run program, so it reads it
**                   without the lock and takes it only to replace it (load / quick program, never while active).
** The control loop NEVER waits on these: it try-locks the LCD (skips a redraw) and waits at most
** PROGRAM_LOCK_CONTROL_MS for a load (then refuses it). Only UI and web tasks wait longer.
*/
SemaphoreHandle_t LCD_mutex=NULL, Program_mutex=NULL;
#define LOCK_UI_MS 5000               // input task: one encoder event (may include a WiFi reconnect)
#define LOCK_WEB_MS 500               // web handlers
#define PROGRAM_LOCK_CONTROL_MS 500   // control loop, load / quick program only (never while active)

struct LockGuard {   // scoped lock; a NULL mutex (before setup() created it - single task then) counts as held
  SemaphoreHandle_t m;
  bool ok;
  LockGuard(SemaphoreHandle_t mx, uint32_t wait_ms) : m(mx), ok(mx==NULL || xSemaphoreTakeRecursive(mx, pdMS_TO_TICKS(wait_ms))==pdTRUE) {}
  ~LockGuard(){ if(m && ok) xSemaphoreGiveRecursive(m); }
  LockGuard(const LockGuard&)=delete;
  LockGuard& operator=(const LockGuard&)=delete;
};  // millis() of the last good kiln temperature reading (freshness check)

PROGRAM_RUN_STATE Program_run_state=PR_NONE; // running program state
const char *Prog_Run_Names[] = {"unknown","Ready","Running","Paused","Aborted","Ended","Waiting"};


/*
** Filesystem definintions
**
*/
#define MAX_FILENAME 30   // directory+name can be max 32 on SPIFFS
#define UPLOAD_TMP_NAME "_upload.tmp"   // uploads land here and are renamed only after they validate
#define MAX_PROGNAME 20   //  - cos we already have /programs/ directory...

const char allowed_chars_in_filename[]="abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ1234567890._";

struct DIRECTORY {
  char filename[MAX_PROGNAME+1];
  uint16_t filesize=0;
  uint8_t sel=0;
};

DIRECTORY* Programs_DIR=NULL;
uint16_t Programs_DIR_size=0;

DIRECTORY* Logs_DIR=NULL;
uint16_t Logs_DIR_size=0;

/* Directory loading errors:
** 1 - cant open "/programs" directory
** 2 - file name is too long or too short (this should not happened)
** 3 - 
*/

 
/* 
** Spiffs settings
**
*/
#define PRG_DIRECTORY "/programs"
#define PRG_DIRECTORY_X(x) PRG_DIRECTORY x
const char *PRG_Directory = PRG_DIRECTORY;  // I started to use it so often... so this will take less RAM then define

const char *LOG_Directory = "/logs";

#define FORMAT_SPIFFS_IF_FAILED true

/*
**  Preference definitions
*/
#define PREFS_FILE "/etc/pidkiln.conf"

// Other variables
//
typedef enum { // program menu positions
  PRF_NONE,
  PRF_WIFI_SSID,
  PRF_WIFI_PASS,
  PRF_WIFI_MODE,      // 0 - connect to AP if failed, be AP; 1 - connect only to AP; 2 - be only AP
  PRF_WIFI_RETRY_CNT,
  PRF_WIFI_AP_NAME,
  PRF_WIFI_AP_USERNAME,
  PRF_WIFI_AP_PASS,

  PRF_HTTP_JS_LOCAL,

  PRF_AUTH_USER,
  PRF_AUTH_PASS,

  PRF_NTPSERVER1,
  PRF_NTPSERVER2,
  PRF_NTPSERVER3,
  PRF_GMT_OFFSET,
  PRF_DAYLIGHT_OFFSET,
  PRF_INIT_DATE,
  PRF_INIT_TIME,
  
  PRF_PID_WINDOW,
  PRF_PID_KP,
  PRF_PID_KI,
  PRF_PID_KD,
  PRF_PID_POE,
  PRF_PID_TEMP_THRESHOLD,

  PRF_LOG_WINDOW,
  PRF_LOG_LIMIT,

  PRF_MIN_TEMP,
  PRF_MAX_TEMP,
  PRF_MAX_HOUSING_TEMP,
  PRF_THERMAL_RUN,
  PRF_ALARM_TIMEOUT,
  PRF_ERROR_GRACE_COUNT,
  PRF_CT_ON_MIN,

  PRF_DBG_SERIAL,
  PRF_DBG_SYSLOG,
  PRF_SYSLOG_SRV,
  PRF_SYSLOG_PORT,

  PRF_end
} PREFERENCES;

const char *PrefsName[]={
"None","WiFi_SSID","WiFi_Password","WiFi_Mode","WiFi_Retry_cnt","WiFi_AP_Name","WiFi_AP_Username","WiFi_AP_Pass",
"HTTP_Local_JS",
"Auth_Username","Auth_Password",
"NTP_Server1","NTP_Server2","NTP_Server3","GMT_Offset_sec","Daylight_Offset_sec","Initial_Date","Initial_Time",
"PID_Window","PID_Kp","PID_Ki","PID_Kd","PID_POE","PID_Temp_Threshold",
"LOG_Window","LOG_Files_Limit",
"MIN_Temperature","MAX_Temperature","MAX_Housing_Temperature","Thermal_Runaway","Alarm_Timeout","MAX31855_Error_Grace_Count","CT_On_Min_Current",
"DBG_Serial","DBG_Syslog","DBG_Syslog_Srv","DBG_Syslog_Port",
};

// Preferences types definitions
typedef enum {
 NONE,        // when this value is set - prefs item is off
 UINT8,
 UINT16,
 INT16,
 INT32,
 STRING,
 VFLOAT,
} TYPE;


// Structure for keeping preferences values
struct PrefsStruct {
  TYPE type=NONE;
  union {
    uint8_t uint8;
    uint16_t uint16;
    int16_t int16;
    int32_t int32;
    char *str;
    double vfloat;
  } value;
};

struct PrefsStruct Prefs[PRF_end];

// Pointer to a log file
File CSVFile,LOGFile;

/*
** Other stuff
**
*/
const char *PVer = "PIDKiln v1.5";
const char *PDate = "2024.12.18";

// If defined debug - do debug, otherwise comment out all debug lines
#define DBG if(DEBUG)

// Empty syslog instance
WiFiUDP udpClient;
Syslog syslog(udpClient, SYSLOG_PROTO_IETF);


#define JS_JQUERY "https://ajax.googleapis.com/ajax/libs/jquery/3.4.1/jquery.min.js"
#define JS_CHART "https://cdn.jsdelivr.net/npm/chart.js@2.9.3/dist/Chart.bundle.min.js"
#define JS_CHART_DS "https://cdn.jsdelivr.net/npm/chartjs-plugin-datasource"


/*
** Function defs
**
*/
void load_msg(char msg[MAX_CHARS_PL]);
boolean return_LCD_string(char* msg,char* rest, int mod, uint16_t screen_w=SCREEN_W);
void LCD_Display_program_summary(int dir=0,byte load_prg=0);
void LCD_Display_quick_program(int dir=0,byte pos=0);

uint8_t Cleanup_program(uint8_t err=0);
uint8_t Load_program(char *file=0);
void ABORT_Program(uint8_t error=0);
