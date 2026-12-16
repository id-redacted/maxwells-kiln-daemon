/*
** Pidkiln program routines - main program functions and all PID magic
**
*/
#include <PID_v1.h>
#include <SPI.h>

// Other variables
//
hw_timer_t *timer = NULL;
volatile SemaphoreHandle_t timerSemaphore;
portMUX_TYPE timerMux = portMUX_INITIALIZER_UNLOCKED;


/*
** Core/main program functions
**
*/

// Setup timer function
//
void IRAM_ATTR onTimer(){
  // Increment the counter and set the time of ISR
  //portENTER_CRITICAL_ISR(&timerMux);
  //portEXIT_CRITICAL_ISR(&timerMux);
  // Give a semaphore that we can check in the loop
  xSemaphoreGiveFromISR(timerSemaphore, NULL);
  // It is safe to use digitalRead/Write here if you want to toggle an output
}


// Load program from disk to memory - validate it
//
byte add_program_line(String& linia){
uint16_t prg[3];
uint8_t a=0;

  // Line dddd:dddd:dddd (temperature:time in minutes:time in minutes) - validated in parse_program_line()
  if(Program_size>=MAX_PRG_LENGTH) return 6;   // Program[] is full - more lines would write past its end
  DBG dbgLog(LOG_DEBUG,"[PRG] Sanitizing line: '%s'\n",linia.c_str());
  if(linia.length()>255) return 2;               // parse_program_line() takes a uint8_t length (Load_program limits it to 15 anyway)
  if((a=parse_program_line(linia.c_str(),linia.length(),Prefs[PRF_MAX_TEMP].value.uint16,prg))) return a;   // PRG_LINE_* codes
  Program[Program_size].temp=prg[0];
  Program[Program_size].togo=prg[1];
  Program[Program_size].dwell=prg[2];
  DBG dbgLog(LOG_DEBUG,"[PRG] Program_pos: %d, Temp: %dC Time to: %ds Dwell: %ds\n",Program_size,Program[Program_size].temp,Program[Program_size].togo,Program[Program_size].dwell);
  Program_size++;
  return 0;
}


// Load program from file to memory - return 0 if success
//
uint8_t Load_program(char *file){
String line;
char file_path[32];
uint8_t err=0;
uint16_t pos=0;
int sel;
File prg;

  if(file){  // if function got an argument - this can happen if you want to validate new program uploaded by http
    sprintf(file_path,"%s/%s",PRG_Directory,file);
    DBG dbgLog(LOG_DEBUG,"[PRG] Got pointer to load:'%s'\n",file);
    Program_name=String(file);
  }else{
    if((sel=Find_selected_program())<0) return Cleanup_program(1);
    sprintf(file_path,"%s/%s",PRG_Directory,Programs_DIR[sel].filename);
    Program_name=String(Programs_DIR[sel].filename);
  }
  DBG dbgLog(LOG_INFO,"[PRG] Load program name: '%s'\n",file_path);
  
  if(prg = SPIFFS.open(file_path,"r")){
    Program_desc="";  // erase current program
    Program_size=0;
    while(prg.available()){
      line=prg.readStringUntil('\n');
      line.trim();
      if(!line.length()) continue; // empty line - skip it
      
      DBG dbgLog(LOG_DEBUG,"[PRG] Raw line: '%s'\n",line.c_str());
      if(line.startsWith("#")){ // skip every comment line
        DBG dbgLog(LOG_DEBUG,"[PRG]  comment");
        if(!Program_desc.length()){
          line=line.substring(1);  // If it's the first line with comment - copy it without trailing #
          line.trim();
          Program_desc=line;
        }
      }else{
        // Sanitize every line - if it's have a comment - strip ip, then check if this are only numbers and ":" - otherwise fail
        if(pos=line.indexOf("#")){
          line=line.substring(0,pos);
          line.trim(); // trim again after removing comment
        }
        
        if(line.length()>15) return Cleanup_program(2);  // program line too long
        else if(err=add_program_line(line)) return Cleanup_program(err); // line adding failed!!
        
        DBG dbgLog(LOG_DEBUG,"[PRG] San line: '%s'\n",line.c_str());
      }
    }
    DBG dbgLog(LOG_DEBUG,"[PRG] Found description: %s\n",Program_desc.c_str());
    if(!Program_desc.length()) Program_desc="No description";   // if after reading file program still has no description - add it
    
    return 0;
  }return Cleanup_program(1);
}


// Load programs directory into memory - to sort it etc for easier processing
//
uint8_t Load_programs_dir(){
uint16_t count=0;
File dir,file;

  dir = SPIFFS.open(PRG_Directory);
  if(!dir) return 1;  // directory open failed
  DBG dbgLog(LOG_INFO,"[PRG] Loading directory...\n");
  while(dir.openNextFile()) count++;  // not the prettiest - but we count files first to do proper malloc without fragmenting memory
  DBG dbgLog(LOG_DEBUG,"[PRG]\tcounted %d files\n",count);
  if(Programs_DIR){
    free(Programs_DIR);
    Programs_DIR=NULL;
  }
  Programs_DIR=(DIRECTORY*)MALLOC(sizeof(DIRECTORY)*count);
  Programs_DIR_size=0;
  dir.rewindDirectory();
  while((file=dir.openNextFile()) && Programs_DIR_size<=count){    // now we do actual loading into memory
    char tmp[32];
    uint8_t len2;
    
    strcpy(tmp,file.name());
    len2=strlen(tmp);
    if(len2>31 || len2<2) return 2; // file name with dir too long or just /
    DBG dbgLog(LOG_DEBUG,"[PRG] Processing filename: %s\n",tmp);
/* Outdated with ESP32 IC 2.0+
    fname=strchr(tmp+1,'/');        // seek for the NEXT directory separator...
    fname++;                        //  ..and skip it
*/
    if(!strcmp(tmp,"index.html")) continue;   // skip index file
    strcpy(Programs_DIR[Programs_DIR_size].filename,tmp);
    Programs_DIR[Programs_DIR_size].filesize=file.size();
    Programs_DIR[Programs_DIR_size].sel=0;
    
    DBG dbgLog(LOG_DEBUG,"[PRG] FName: %s\t FSize:%d\tSel:%d\n",Programs_DIR[Programs_DIR_size].filename,Programs_DIR[Programs_DIR_size].filesize,Programs_DIR[Programs_DIR_size].sel);
    
    Programs_DIR_size++;
  }
  dir.close();

  // sorting... slooow but easy
  bool nok=true;
  while(nok){
    nok=false;
    if(Programs_DIR_size>1) // if we have at least 2 progs
      for(int a=0; a<Programs_DIR_size-1; a++){
        DIRECTORY tmp;
        if(strcmp(Programs_DIR[a].filename,Programs_DIR[a+1].filename)>0){
          tmp=Programs_DIR[a];
          Programs_DIR[a]=Programs_DIR[a+1];
          Programs_DIR[a+1]=tmp;
          nok=true;
        }
      }    
   }

  if(Programs_DIR_size) Programs_DIR[0].sel=1; // make first program selected if we have at least one
  return 0;
}


// Edit program step
//
void Update_program_step(uint8_t sstep, uint16_t stemp, uint16_t stime, uint16_t sdwell){
  if(Program_run_size<=sstep)
    if(Program_run_size==sstep){ // we are out of the program - but this is just NEXT step, we can add
      Program_run_size++;
      Program_run=(PROGRAM *)REALLOC(Program_run,sizeof(PROGRAM)*Program_run_size);
    }else return;   // we are out of the program - we can edit it

  Program_run[sstep].temp=stemp;
  Program_run[sstep].togo=stime;
  Program_run[sstep].dwell=sdwell;
}


// Initizalize program - clear memory
//
boolean Initialize_program_to_run(){
  if(!load_allowed(Program_run_state)){   // never free/replace the program while it's firing
    DBG dbgLog(LOG_ERR,"[PRG] Refusing to replace the program while one is active (state %d)\n",(int)Program_run_state);
    return false;
  }
  if(!Program_run_size) return true;
  if(Program_run!=NULL){
    free(Program_run);
    Program_run=NULL;
  }
  if(Program_run_desc!=NULL){
    free(Program_run_desc);
    Program_run_desc=NULL;
  }
  if(Program_run_name!=NULL){
    free(Program_run_name);
    Program_run_name=NULL;
  }
  Program_run_size=0;
  DBG dbgLog(LOG_INFO,"[PRG] Initialized new in-memory program\n");
  return true;
}


// Copy selected/loaded program to RUN program memory
//
boolean Load_program_to_run(){
  Control_task_check("Load_program_to_run");

  LockGuard prg(Program_mutex,PROGRAM_LOCK_CONTROL_MS);   // staged program in, run program out - readers in web/input
  if(!prg.ok){
    DBG dbgLog(LOG_ERR,"[PRG] Program data busy - load refused, try again\n");
    return false;
  }
  if(!Initialize_program_to_run()) return false;
  Program_run=(PROGRAM *)MALLOC(sizeof(PROGRAM)*Program_size);
  for(uint8_t a=0;a<Program_size;a++) Program_run[a]=Program[a];
  
  Program_run_desc=(char *)MALLOC((Program_desc.length()+1)*sizeof(char));
  strcpy(Program_run_desc,Program_desc.c_str());
  Program_run_name=(char *)MALLOC((Program_name.length()+1)*sizeof(char));
  strcpy(Program_run_name,Program_name.c_str());
  Program_run_size=Program_size;
  Program_run_state=PR_READY;
  return true;
}


/*
** Helping functions
**
*/

// Find selected program
//
int Find_selected_program(){
  for(uint16_t a=0; a<Programs_DIR_size; a++) if(Programs_DIR[a].sel>0) return a;
  return -1;  // in case there is NO selected program or there can be no programs at all
}


// Move program selection up/down
//
void rotate_selected_program(int dir){
int a = Find_selected_program();

  DBG dbgLog(LOG_INFO,"[PRG] Rotating programs. For a:%d, dir: %d, selected?:%d, dir_size:%d\n",a,dir,Programs_DIR[a].sel,Programs_DIR_size);
  if(dir<0 && a>0){   // if we are DOWN down and we can a>0 - do it, if we can't - do nothing
    Programs_DIR[a].sel=0;  // delete old selection
    Programs_DIR[a-1].sel=1;
  }else if(dir>0 && a<(Programs_DIR_size-1)){   // if we are going UP and there is more programs - do it, if it's the end of program list, do nothing
    Programs_DIR[a].sel=0;  // delete old selection
    Programs_DIR[a+1].sel=1;
  }
}


// Short function to cleanup program def. after failed load
//
byte Cleanup_program(byte err){
  Program_size=0;
  Program_desc="";
  Program_name="";
  for(byte a=0;a<MAX_PRG_LENGTH;a++) Program[a].temp=Program[a].togo=Program[a].dwell=0;
  DBG dbgLog(LOG_INFO,"[PRG] Cleaning up program with error %d\n",err);
  return err;
}


// Erase program from disk
//
boolean Erase_program_file(){
char file[32];

  sprintf(file,"%s/%s",PRG_Directory,Programs_DIR[Find_selected_program()].filename);
  DBG dbgLog(LOG_INFO,"[PRG] !!! Erasing file from disk: %s",file);
  return SPIFFS.remove(file);
}


// Cleanly end program
//
void END_Program(){
  Control_task_check("END_Program");

  DBG dbgLog(LOG_INFO,"[PRG] Ending program cleanly\n");
  // Size the external watchdog timeout from this (must be well above it): longest gap between heartbeat updates
  DBG dbgLog(LOG_INFO,"[PRG] Longest control loop gap during this program: %u ms\n",(unsigned)ControlHeartbeat.max_gap_ms);
  Program_run_state=PR_ENDED;
  KilnPID.SetMode(MANUAL);
  Force_Outputs_Off();
  Persist_firing(false);
  Program_run_end=time(NULL);
  Close_log_file();
  set_temp=0;
  pid_out=0;
  Program_run_step=-1;
}


// Abort program if something goes wrong - this has no real meaning now - perhaps later...
//
void ABORT_Program(uint8_t error){
  Control_task_check("ABORT_Program");

  // PR_THRESHOLD is an active state too (PID keeps driving the heater) - aborts must work there as well
  if(program_is_active(Program_run_state)){
    // Latch the alarm and open both contactors BEFORE any state change: END_Program passes through PR_ENDED and
    // closes the log (slow SPIFFS), and a Start in that window must not be accepted.
    Force_Outputs_Off();
    START_Alarm(error);   // latches first thing after the outputs (it also writes NVS - slower)
    Program_error=error;
    DBG dbgLog(LOG_INFO,"[PRG] Aborting program with error: %d\n",Program_error);
    END_Program();
    Program_run_state=PR_ABORTED;
  }
}


// Pause program. We are keeping current temperature and wait until it's resumed
//
void PAUSE_Program(){
  Control_task_check("PAUSE_Program");
  if(Program_run_state==PR_RUNNING) Program_run_state=PR_PAUSED;
}


// Resume pasued program.
//
void RESUME_Program(){
  Control_task_check("RESUME_Program");
  if(Program_run_state==PR_PAUSED) Program_run_state=PR_RUNNING;
}


// Recalculate ETA based on current step
//
void Program_recalculate_ETA(boolean dwell=false){

  Program_run_end=time(NULL);
  for(uint16_t a=Program_run_step; a<Program_run_size;a++){
    if(!dwell) Program_run_end+=Program_run[a].togo*60;
    else dwell=false;   // If we start counting with dwell=true - next step shoud start as a normal step, so dwell=fasle;
    Program_run_end+=Program_run[a].dwell*60;
  }
}


// This is functional called every second - if program is running. It calculates temperature grow, sets targets etc.
//
// Monotonic seconds since boot - step timing only (time() is for display and logs: NTP/clock resets move it)
int64_t mono_s(){ return esp_timer_get_time()/1000000LL; }

void Program_calculate_steps(boolean prg_start=false){
static int64_t step_start,next_step_end;
static uint16_t cnt1=1,cnt2=1;
static boolean is_it_dwell=false;

  if(prg_start){  // starting program - do some startup stuff
    Program_run_step=-1; cnt1=0;
    step_start=mono_s();
    next_step_end=step_start-1;   // there was no previous step - so it has ended NOW
    cnt2=999;                // make sure we will parse first step
    is_it_dwell=false;        // last step was dwell
  }

  // Logging stuff - cnt1 - counter for this. If Prefs[PRF_LOG_WINDOW].value.uint16 == 0 - no logging
  cnt1++;
  if(Prefs[PRF_LOG_WINDOW].value.uint16 && cnt1>Prefs[PRF_LOG_WINDOW].value.uint16){
    cnt1=1;
    Add_log_line();
  }
    
  // Program recalc stuff - cnt2 - counter for it
  cnt2++;
  if(cnt2>10){
    cnt2=1;

    if(Program_run_state==PR_PAUSED){   // if we are paused - calculate new ETA end exit
      Program_recalculate_ETA(false);
      next_step_end+=10;                // this is not precise but should be enough
      return;
    }

    if(Prefs[PRF_PID_TEMP_THRESHOLD].value.int16>-1 && set_temp){       // check if we are in threshold window and there is temperature set already - if not, pause
      //DBG Serial.printf("[PRG] Temperature in TEMP_THRESHOLD. Kiln_temp:%.1f Set_temp:%.1f Window:%d\n",kiln_temp,set_temp,Prefs[PRF_PID_TEMP_THRESHOLD].value.int16);
      if(kiln_temp+Prefs[PRF_PID_TEMP_THRESHOLD].value.int16 < set_temp || kiln_temp-Prefs[PRF_PID_TEMP_THRESHOLD].value.int16 > set_temp){   // set_temp must be between kiln_temp +/- temp_threshold 
        DBG dbgLog(LOG_INFO,"[PRG] Temperature in TEMP_THRESHOLD. Kiln_temp:%.1f Set_temp:%.1f Window:%d\n",kiln_temp,set_temp,(int)Prefs[PRF_PID_TEMP_THRESHOLD].value.int16);
        //PAUSE_Program();
        Program_run_state=PR_THRESHOLD;
        Program_recalculate_ETA(false);
        next_step_end+=10; 
        return;
      }else if(Program_run_state==PR_THRESHOLD) Program_run_state=PR_RUNNING;     
    }

    // calculate next step
    if(step_ended(step_start,next_step_end,mono_s())){
      DBG dbgLog(LOG_DEBUG,"[DBG] Calculating new step!\n");
      if(!is_it_dwell){  // we have finished full step togo+dwell (or this is first step)
        Program_run_step++; // lets icrement step
        
        if(Program_run_step>=Program_run_size){  //we have passed the last step - end program
          END_Program();
          return;
        }
        DBG dbgLog(LOG_DEBUG,"[PRG] Calculating new NORMAL step!\n");
        is_it_dwell=true;   // next step will be dwell
        step_start=mono_s();
        next_step_end=step_start+Program_run[Program_run_step].togo*60;
        DBG dbgLog(LOG_DEBUG,"[PRG] Next step:%lld Start step:%lld Togo:%d Run_step:%d/%d Set_temp:%.3f\n",next_step_end,step_start,Program_run[Program_run_step].togo,Program_run_step,Program_run_size,set_temp);
        
        if(Program_run_step>0){ // is this a next step?
          temp_incr=ramp_rate_per_s(Program_run[Program_run_step-1].temp,Program_run[Program_run_step].temp,Program_run[Program_run_step].togo);
          DBG dbgLog(LOG_DEBUG,"[PRG] temp_inc:%f Step_temp:%d Step-1_temp:%d\n",temp_incr,Program_run[Program_run_step].temp,Program_run[Program_run_step-1].temp);
        }else{      // or this is teh first one?
          DBG dbgLog(LOG_DEBUG,"[DBG] First step.\n");
          set_temp=kiln_temp;
          temp_incr=ramp_rate_per_s(kiln_temp,Program_run[Program_run_step].temp,Program_run[Program_run_step].togo);
        }
        Program_recalculate_ETA(false);   // recalculate ETA for normal step
      }else{
        DBG dbgLog(LOG_DEBUG,"[DBG] Calculating new DWELL step!");
        is_it_dwell=false;      // next step will be normal
        temp_incr=0;
        step_start=mono_s();
        next_step_end=step_start+Program_run[Program_run_step].dwell*60;
        set_temp=Program_run[Program_run_step].temp;
        DBG dbgLog(LOG_DEBUG,"[PRG] Next step:%lld Start step:%lld Togo:%d Run_step:%d/%d Set_temp:%f\n",next_step_end,step_start,Program_run[Program_run_step].dwell,Program_run_step,Program_run_size,set_temp);
        Program_recalculate_ETA(true);  // recalculate ETA for dwell
      }
    }
    DBG dbgLog(LOG_INFO,"[PRG] Curr temp: %.0f, Set_temp: %.0f, Incr: %.2f Pid_out:%.2f Step: %d\n", kiln_temp, set_temp, temp_incr, pid_out*PID_WINDOW_DIVIDER, Program_run_step);
  }

  // increase desired temperature - but never past this step's target (a late step end holds it there)
  if(Program_run_state!=PR_PAUSED && Program_run_state!=PR_THRESHOLD && Program_run_step>=0 && Program_run_step<Program_run_size)
    set_temp=ramp_setpoint(set_temp,temp_incr,Program_run[Program_run_step].temp);
}


/*
** Command queue. Web and LCD/encoder call Control_Request(); Program_Loop runs Control_Process() at the start of each
** iteration. Only the control task changes program state, the PID and the outputs (rules: command_allowed()).
*/

// Log if a state-changing function runs outside the control task (it would race Program_Loop)
void Control_task_check(const char *fn){
  if(Control_Task && xTaskGetCurrentTaskHandle()!=Control_Task)
    DBG dbgLog(LOG_ERR,"[PRG] !!! %s called outside the control task - use Control_Request()\n",fn);
}

// One-step program built from the LCD quick-program screen
boolean Quick_program_to_run(uint16_t temp, uint16_t togo, uint16_t dwell){
const char *desc="Manually created quick program.", *name="QuickProgram";

  if(temp>Prefs[PRF_MAX_TEMP].value.uint16) temp=Prefs[PRF_MAX_TEMP].value.uint16;
  LockGuard prg(Program_mutex,PROGRAM_LOCK_CONTROL_MS);
  if(!prg.ok){
    DBG dbgLog(LOG_ERR,"[PRG] Program data busy - quick program refused, try again\n");
    return false;
  }
  if(!Initialize_program_to_run()) return false;
  Program_run_desc=(char *)MALLOC(strlen(desc)+1);
  strcpy(Program_run_desc,desc);
  Program_run_name=(char *)MALLOC(strlen(name)+1);
  strcpy(Program_run_name,name);
  Update_program_step(0, temp, togo, dwell);
  Program_run_state=PR_READY;
  return true;
}

void Control_Execute(const ControlRequest &r){
  if(!command_allowed(r.cmd,Program_run_state,Alarm.latched)){
    DBG dbgLog(LOG_INFO,"[PRG] Command %d refused in state %d (alarm latched:%d)\n",(int)r.cmd,(int)Program_run_state,(int)Alarm.latched);
    return;
  }
  switch(r.cmd){
    case CMD_START:     START_Program(); break;
    case CMD_RESUME:    RESUME_Program(); break;
    case CMD_PAUSE:     PAUSE_Program(); break;
    case CMD_END:       END_Program(); break;
    case CMD_ABORT:     ABORT_Program(r.arg ? r.arg : PR_ERR_USER_ABORT); break;
    case CMD_ACK_ALARM: ACK_Alarm(); break;
    case CMD_LOAD:      Load_program_to_run(); break;
    case CMD_QUICK:     Quick_program_to_run(r.temp, r.togo, r.dwell); break;
    case CMD_RETUNE:    KilnPID.SetTunings(Prefs[PRF_PID_KP].value.vfloat,Prefs[PRF_PID_KI].value.vfloat,Prefs[PRF_PID_KD].value.vfloat); break;
    default: break;
  }
}

// Called from any task. END/ABORT also open both contactors right away (works even if the control loop is hung).
// Returns false if the command couldn't be queued (END/ABORT are then still carried out via the pending flags).
boolean Control_Request(CONTROL_CMD cmd, uint8_t arg, uint16_t temp, uint16_t togo, uint16_t dwell){
ControlRequest r={cmd,arg,temp,togo,dwell};

  if(command_opens_outputs(cmd) && program_is_active(Program_run_state)) Force_Outputs_Off();
  if(Control_Task && xTaskGetCurrentTaskHandle()==Control_Task){   // already in the control loop - just do it
    Control_Execute(r);
    return true;
  }
  bool ok = Control_Queue && (command_opens_outputs(cmd) ? xQueueSendToFront(Control_Queue,&r,0) : xQueueSend(Control_Queue,&r,0))==pdTRUE;
  if(!ok){
    if(cmd==CMD_ABORT) Pending_abort_err = arg ? arg : PR_ERR_USER_ABORT;
    else if(cmd==CMD_END) Pending_end=true;
    DBG dbgLog(LOG_ERR,"[PRG] !!! Control queue full - command %d %s\n",(int)cmd,command_opens_outputs(cmd)?"kept as pending stop":"dropped");
  }
  return ok;
}

void Control_Process(){
ControlRequest r;

  if(Pending_abort_err){ uint8_t e=Pending_abort_err; Pending_abort_err=0; if(program_is_active(Program_run_state)) ABORT_Program(e); }
  if(Pending_end){ Pending_end=false; if(program_is_active(Program_run_state)) END_Program(); }
  if(!Control_Queue) return;
  while(xQueueReceive(Control_Queue,&r,0)==pdTRUE) Control_Execute(r);
}


// Start running the in memory program
//
void START_Program(){
  Control_task_check("START_Program");

  // Needs a loaded program, not already active (pause/resume is separate) and no latched alarm (acknowledge first)
  if(!start_allowed(Program_run_state, Alarm.latched)){
    DBG dbgLog(LOG_INFO,"[PRG] Start refused - state:%d alarm latched:%d\n",(int)Program_run_state,(int)Alarm.latched);
    return;
  }
  
  DBG dbgLog(LOG_INFO,"[PRG] Starting new program!");
  // Initialise everything first and publish PR_RUNNING LAST - Program_Loop (other core) acts on the state at once.
  // The safety contactor (EMR) is closed by Program_Loop, which owns the outputs while a program is active.
  Program_start_temp=kiln_temp;
  Energy_Usage=0;
#ifdef ENERGY_MON_PIN
  CT_Low_Warnings=0;
#endif
  Program_error=0;
  TempA_errors=TempB_errors=0;  // Reset temperature errors
  TempA_last_ok_ms=millis();     // freshness window starts now
  Reset_Runaway_Check();

  KilnPID.SetTunings(Prefs[PRF_PID_KP].value.vfloat,Prefs[PRF_PID_KI].value.vfloat,Prefs[PRF_PID_KD].value.vfloat,Prefs[PRF_PID_POE].value.uint8); // set actual PID parameters
  Program_run_start=time(NULL);
  Program_calculate_steps(true);
  HeaterWindow.begin(millis());

  //tell the PID to range between 0 and the full window size/PID_WINDOW_DIVIDER. It's divided by 100 (default value of PID_WINDOW_DIVIDER) to have minimal window size faster above 1/25s - so SSR will be able to switch (zero switch)
  KilnPID.SetOutputLimits(0, Prefs[PRF_PID_WINDOW].value.uint16/PID_WINDOW_DIVIDER);
  KilnPID.SetMode(AUTOMATIC);

  DBG dbgLog(LOG_INFO,"[PRG] Trying to start log - window size:%d\n",Prefs[PRF_LOG_WINDOW].value.uint16);
  if(Prefs[PRF_LOG_WINDOW].value.uint16){ // if we should create log file
    DBG dbgLog(LOG_INFO,"[PRG] Trying to create logs");
    Init_log_file();
    Add_log_line();
  }
  Persist_firing(true);   // found set at boot = this firing was cut short (power loss) -> alarm
  Program_run_state=PR_RUNNING;
}


// Thermal runaway / heating failure detection - logic in src/kiln/kiln_safety.cpp (RunawayDetector)
//
static RunawayDetector Runaway;

void Reset_Runaway_Check(){
  Runaway.reset();
}

void Thermal_Runaway_Check(){
uint16_t window_min=Prefs[PRF_THERMAL_RUN].value.uint16;

  if(Runaway.update(millis(),set_temp,kiln_temp,window_min)){
    DBG dbgLog(LOG_ERR,"[PRG] Safety check failed - no %.0fC rise in %d min while heating (kiln:%.1f set:%.1f)\n",RUNAWAY_MIN_RISE,window_min,kiln_temp,set_temp);
    ABORT_Program(PR_ERR_THERMAL_RUNAWAY);
  }
}


// Check all possible safety measures - if something is wrong - abort
//
void SAFETY_Check(){
LimitResult lim;

  Thermal_Runaway_Check();
  lim=check_limits(kiln_temp,case_temp,Prefs[PRF_MIN_TEMP].value.uint8,Prefs[PRF_MAX_TEMP].value.uint16,Prefs[PRF_MAX_HOUSING_TEMP].value.uint16);
  if(lim.too_cold){
    DBG dbgLog(LOG_ERR,"[PRG] Safety check failed - MIN temperature < %d\n",Prefs[PRF_MIN_TEMP].value.uint8);
    ABORT_Program(PR_ERR_TOO_COLD);
  }else if(lim.too_hot){
    DBG dbgLog(LOG_ERR,"[PRG] Safety check failed - MAX temperature > %d\n",Prefs[PRF_MAX_TEMP].value.uint16);
    ABORT_Program(PR_ERR_TOO_HOT);  
  }
  if(lim.housing_too_hot){
    DBG dbgLog(LOG_ERR,"[PRG] Safety check failed - MAX housing temperature > %d\n",Prefs[PRF_MAX_HOUSING_TEMP].value.uint16);
    ABORT_Program(PR_ERR_TOO_HOT_HOUSING);
  }
}


// Function that create task to handle program running
//
void Program_Loop(void * parameter){
static uint16_t cnt1=0;
uint32_t now;

  // Subscribe this (and only this) task to the task watchdog - see CONTROL_WDT_TIMEOUT_MS
  if(esp_task_wdt_add(NULL)!=ESP_OK){
    DBG dbgLog(LOG_ERR,"[PRG] !!! Failed to subscribe control loop to task watchdog\n");
  }

 for(;;){

    esp_task_wdt_reset();   // feed watchdog - if this loop hangs, ESP32 resets and heater outputs go OFF
    Control_Process();      // web/LCD commands - executed here, in the only task that changes program state
    now = millis();
#ifdef BENCH_TEST_HANG_AFTER_S
    { static uint32_t active_since=0;   // bench test: simulate a hung control loop (see PIDKiln.h)
      if(!program_is_active(Program_run_state)) active_since=0;
      else if(!active_since) active_since=now;
      else if(now-active_since > BENCH_TEST_HANG_AFTER_S*1000UL){
        DBG dbgLog(LOG_ERR,"[PRG] !!! BENCH TEST: hanging control loop now (SSR1=%d EMR=%d)\n",digitalRead(SSR1_RELAY_PIN),digitalRead(EMR_RELAY_PIN));
        for(;;){}    // outputs frozen as they are - heartbeat stops, task watchdog resets after CONTROL_WDT_TIMEOUT_MS
      }
    }
#endif
 
    // Interrupts triggered ones per second
    // 
    if (xSemaphoreTake(timerSemaphore, 0) == pdTRUE){

      // Update temperature readout
      Update_TemperatureA();

      // Alarm output follows the latch (re-asserted every second; only ACK_Alarm() clears it)
      digitalWrite(ALARM_PIN, Alarm.latched ? HIGH : LOW);

      // Do slow stuff every 10th second - cnt1=[0..9]
      //
      if(cnt1>9) cnt1=0;
      else cnt1++;
#ifdef MAXCS2
      if(cnt1==3){  // just to make it in other time then next if cnt1
        Update_TemperatureB();      // this does not have to be updated so often as kiln temp
      }
#endif
#ifdef ENERGY_MON_PIN
      // CT saw current while the heater is commanded OFF (Power_Loop sets this every 500 ms while it persists)
      if(CT_Fault==CT_CURRENT_WHEN_OFF){
        CT_Fault=CT_OK;
        if(program_is_active(Program_run_state) || !Alarm.latched)
          DBG dbgLog(LOG_ERR,"[PRG] !!! Heater current %.1f A while commanded OFF - welded contactor or wiring fault\n",(float)CT_Irms);
        if(program_is_active(Program_run_state)) ABORT_Program(PR_ERR_CURRENT_WHEN_OFF);   // opens the safety contactor
        else START_Alarm(PR_ERR_CURRENT_WHEN_OFF);   // idle and still current: both contactors / wiring - hardware must act
      }
#endif
      // Do Main view screen refreshing if there is a program and if it's running
      // Try-lock only: if a menu is being drawn, skip this redraw rather than stall the control loop
      if(LCD_State==SCR_MAIN_VIEW && Program_run_size && LCD_Main==MAIN_VIEW1){
        LockGuard lcd(LCD_mutex,0);
        if(lcd.ok) LCD_display_mainv1();
      }

      if(program_is_active(Program_run_state)){
        // Do all the program recalc
        Program_calculate_steps();

        if(cnt1==6){
          SAFETY_Check();
        }else if(cnt1==9){
          cnt1=0;
          if(LCD_State==SCR_MAIN_VIEW && LCD_Main==MAIN_VIEW2 && (Program_run_state==PR_RUNNING || Program_run_state==PR_PAUSED)){   // was missing the screen check: drew over menus
            LockGuard lcd(LCD_mutex,0);
            if(lcd.ok) LCD_display_mainv2();
          }
          DBG dbgLog(LOG_INFO,"[PRG] Pid_out RAW:%.2f Pid_out:%.2f Now-window:%d WindowSize:%d Prg_state:%d\n",pid_out,pid_out*PID_WINDOW_DIVIDER,(now - HeaterWindow.start_ms), Prefs[PRF_PID_WINDOW].value.uint16, (byte)Program_run_state);
        }
       }
    }

    // Temperature freshness - checked every iteration, so it also catches a 1 Hz timer/semaphore that stopped
    if(program_is_active(Program_run_state) && temp_stale(millis(),TempA_last_ok_ms,Prefs[PRF_ERROR_GRACE_COUNT].value.uint8)){
      DBG dbgLog(LOG_ERR,"[PRG] !!! No good kiln temperature reading for %u ms - aborting\n",(unsigned)(millis()-TempA_last_ok_ms));
      ABORT_Program(PR_ERR_TEMP_STALE);
    }

    // Do the PID stuff
    if(program_is_active(Program_run_state)){
      Enable_EMR();   // run enable - idempotent; the external watchdog opens it independently if the heartbeat stops
      KilnPID.Compute();

      if (HeaterWindow.update(now, Prefs[PRF_PID_WINDOW].value.uint16, pid_out*PID_WINDOW_DIVIDER, RELAY_MIN_PULSE_MS)) Enable_SSR();
      else Disable_SSR();
    }else{
      Force_Outputs_Off();   // invariant: no active program => both contactors open, whatever raced in between
    }

    // Heartbeat for the external hardware watchdog - keep this the LAST thing in the iteration, so it only
    // toggles when everything above ran. Stops (LOW) as soon as the program is no longer active.
    digitalWrite(HEARTBEAT_PIN, ControlHeartbeat.update(millis(),program_is_active(Program_run_state),HEARTBEAT_HALF_PERIOD_MS) ? HIGH : LOW);

    //yield();
    vTaskDelay(10); // This should enable to run other tasks on this core
  }
}


/*
** Main setup function for programs module
*/
void Program_Setup(){
 
  // Start interupt timer handler - 1s
  // Create semaphore to inform us when the timer has fired
  timerSemaphore = xSemaphoreCreateBinary();

  // has now only 1 parameter (frequency). There is an automatic calculation of the divider using different clock sources to achieve the selected frequency.
  timer = timerBegin(1000000);

  // Attach onTimer function to our timer.
  timerAttachInterrupt(timer, &onTimer);

  // Set alarm to call onTimer function every second (value in microseconds).
  // Repeat the alarm (third parameter)
  timerAlarm(timer, 1000000, true, 0);


// For testing!!!
//  Load_program("test_up_down.txt");
//  Load_program_to_run();

  Control_Queue=xQueueCreate(CONTROL_QUEUE_LEN, sizeof(ControlRequest));

  // Control loop runs alone-ish on core 1 (WiFi/network stack is on core 0), above UI/network task priorities.
  xTaskCreatePinnedToCore(
              Program_Loop,          /* Task function. */
              "Program_loop",        /* String with name of task. */
              8192,                  /* Stack size in bytes. */
              NULL,                  /* Parameter passed as input of the task */
              CONTROL_TASK_PRIORITY, /* Priority of the task. */
              &Control_Task,         /* Task handle - Control_Request/Control_task_check compare against it */
              CONTROL_TASK_CORE);    /* Core */
                    
}
