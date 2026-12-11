# maxwells-kiln-daemon
A safety-hardened fork of PIDKiln - an ESP32 PID temperature controller, for any task involving high temperatures - like burning ceramic, glass fusing, soft metal melting, burning lost wax casting forms - and probably much more.

## Changes in this fork (safety)
maxwells-kiln-daemon is forked from [Saur0o0n/PIDKiln](https://github.com/Saur0o0n/PIDKiln) (GPL-2.0).
- **Control loop on its own core** - `Program_Loop` runs on core 1 at priority 12 (was core 0, priority 1, sharing the core with WiFi). For full separation build AsyncTCP with `-DCONFIG_ASYNC_TCP_RUNNING_CORE=0`.
- **Task watchdog guards the control loop** - upstream disabled all watchdogs. Now only `Program_Loop` is subscribed (10 s timeout, panic + reset), so a hung control loop can no longer freeze the heater relay ON, while a hung web server still cannot reset a firing. Abnormal resets are logged at boot; a running program is never resumed after a reset.
- **Outputs forced LOW first in `setup()`** - relay/alarm pins were left floating until the end of setup (after WiFi connect). Hardware pull-downs on the relay driver inputs are still required for the reset/boot window.
- **Aborts work in every active state** - `ABORT_Program()` ignored the `PR_THRESHOLD` state although the heater keeps running in it; web "End" and PID re-tuning also now include it.
- **MAX31856 thermocouples** - kiln and housing thermocouples on MAX31856 boards, with the type set in `PIDKiln.h` (K or N, also S/R), a 60 Hz notch filter, open-circuit detection and the fault register. If the chip loses its configuration, the firing aborts. Small register-level driver, no extra library. Comment out `TC_CHIP_MAX31856` to keep MAX31855 boards.
- **CT current checks** - a CT clamp on one heater leg (GPIO33) is sampled over whole mains cycles every 500 ms. Current while the heater is commanded OFF (welded contactor) aborts the program and latches the alarm; low current while ON (failed element) logs a warning. Replaces EmonLib, which assumed a 10-bit ADC and sampled less than one mains cycle on the ESP32.
- **Power loss mid-firing is detected** - a "firing" flag and the alarm latch are kept in NVS. After a power cut during a firing the controller boots with the alarm latched (error 17) and never resumes; an unacknowledged alarm survives a power cycle.
- **Alarm latches until acknowledged** - any abort, and boot after a watchdog/panic/brownout reset, latch the alarm output (upstream pulsed it for `Alarm_Timeout` seconds, default off). Acknowledge on the web page or LCD; no program can start while it is latched, nor while one is already running.
- **Heartbeat for an external hardware watchdog** - GPIO25 toggles at 10 Hz only while a program is active and the control loop is running (the toggle is the loop's last statement); LOW when idle/ended/aborted. Wire it to a charge pump or retriggerable monostable in series with the safety contactor coil, so a hung or dead ESP32 drops the contactor without relying on firmware.
- **Contactor-safe heater output** - the ON time is latched once per window (at most one contactor close per window) with a 1 s minimum ON/OFF time (`RELAY_MIN_PULSE_MS`); upstream re-evaluated it every 10 ms, so a moving PID output could pulse the relay for a few ms or several times per window.
- **Contactor-friendly defaults** - `PID_Window` 30000 ms (at most one contactor cycle per 30 s; PID gains scaled x6 to match), `MAX_Temperature` 1260 C (stoneware; 1350 was only the MAX31855 limit), `Thermal_Runaway` 20 min. See the guidance in `data/etc/pidkiln.conf`.
- **Thermal runaway check implemented** - `Thermal_Runaway` was documented in `pidkiln.conf` but never used. It now aborts (error `PR_ERR_THERMAL_RUNAWAY`) when heat is requested but the kiln does not gain 5 C within the window. Code default fixed to 0 (disabled), matching the config file - set a value for your kiln.

## Key features:
- Interface accessible both from LCD screen and WWW Webpage
- Unlimited (limited only by storage) temperature programs number, program file size limited to 10KiB (but this is artificial limit - can be extended)
- Internal ESP SPIFFS storage for programs, data, logs, configuration (perhaps later SD - but I'm not sure yet)
- Local preferences on disk, editable with Web interface
- Online monitoring, program management, editing, graphs and kiln control
- Build in clock synchronised with NTP servers (if Internet connected)
- Safety features build in (temperature run out protection, probe failure, SSR failure, kiln insulation failure)
- Online PIDKiln firmware upgrade with web interface
- Syslog type, over the network (UDP) logging to remote server
- ...simply cool and cheap (comparing to commercially available products) all in one solution

### Sample LCD screens
![LCD menu sample](https://raw.githubusercontent.com/Saur0o0n/pidkiln/master/Documentation/images/PIDKiln_LCD_sample2.png)
### Sample Web interface window
![Web interface](https://github.com/Saur0o0n/PIDKiln/blob/master/Documentation/images/PIDKiln-web-chart.jpg)

## Required components:
- ESP32-Wrover board (I've used TTGO with MicroSD)
- MAX31855 breakout board
- K-type thermocouple
- DC->AC solid state relay

Kind of optional, but recommended:
- 128x65 dot matrix LCD 12864B v2
- Rotary encoder with button

Optional:
- DC/AC secondary relay - like SLA-05VDC-SL-C (240V/30A) mechanical relay
- Additional MAX31855 board with K-type thermocouple for housing temperature measuring
- Coil power meter - 30A/1V. This is contact less power meter that generates small current when energy flows inside it's coil. Mine already had burden resistor - so on output it produces -1V to 1V, proportionally it's coil rated for 30A. We just need to measure it to know how much juice flows to the heater.
- Perhaps a kiln :)

## BOM and expenses

Total expenses for this set should be around 30-40$
- ESP32-Wrover board: 11-14$ if exactly like mine, but other ESP32-Wrover you can bought for 6$+
- MAX31855 board: ~2$
- K-type thermocouple: 1$-10$ - depending on max temperature it can withstand
- LCD 12864B: ~5$
- Encoder: 1$
- SSR: 4$ + 4$ for radiator
- 2x10nF capacitors (at least 10nF - with higher capacitance you will have bigger hysteresis, but this actually may be favorable - for now I use 100nF on both MAX31855)

- Mechanical relay EMR SLA-05VDC-SL-C (Songle): 3$


## Why this configuration?

I've already used "kind of" controller made on Linux server and cron procedures, and it was ok.. for a while. Then I bought cheap Chinese controller PC410, just to find out, it is missing most of required stuff (that original PC410 should have), and I already was accustom to be able to see everything over Internet.
So I've made few attempts with Arduino - it was fine, but since I need remote access - ESP will be much better choice. I've started to work on ESP8266, but being afraid that I will be lacking some GPIOs - I've moved to ESP32. And since price difference is negligible, this is the platform of choice for this project.
It is also beneficial, because it has build in flash memory, that I can use for all required data - without need of connecting additional SD cards. Since I had ESP-Wrover (not ESP32-Wroom), I've also utilised it's PSRAM, but since PIDKiln 1.2 you can also use Wroom module (see Wiki).

MAX31855 comparing to more available MAX6675, is better choice since it allow us to work up to 1350C and it has 3,3V logic.

LC12864B is perhaps not the best choice, but I simply had this one already (I've used if before for my 3D printer). Perhaps later I'll change it. Problem with this LCD is that it has 5V logic. Sometimes it works on 3,3V (depending on version), in my case it does. But since it's one way communication (only MISO) hooking it up to 5V for both logic and back light works and does not crash my board. Clean solution would be to use logic voltage translator (there is plenty of them for 1$).

Relays - Main relay is SSR (Solid State Relay) type. It's because we need to switch it fast and often - SSR can do it, but it will get hot, so make sure you have good radiator. Also if you are going to use cheap Chinese knock offs, make sure it's rated twice the output current of your heater(s).
All relays may fail, and they may fail in closed (conductive) state. Because of it, I've also implemented second stage EMR (Electromechanical Relay) relay in case of SSR failure. It's mechanical, so it won't get hot too much. This will allow to turn off the kiln, in case of SSR failure, with EMR (and other way around too). This additional relay (SLA-05VDC-SL-C) is optional.

Initially for kiln housing temperature readout I wanted to use thermistors, but since I've already had MAX31855 connected (and it costs 2$), using additional one requires only 1 new GPIO on ESP. Without hassle to provide reference voltage etc. Low temperature thermocouples are also darn cheap.

## GPIO/PINs connection

**LCD**

Connected to one of three SPI on ESP32 - called VSPI (MOSI-23, MISO-19, CLK-18, CS-5)

ESP32	| LCD
--------|---------
+3.3V	| BLA (this can be also +5V if you wish)
GND	| BLK
4	| RST
GND	| PSB
+5V	| VCC (This should be - for ESP sake - 3,3V, but my LCD doesn't work with lower voltage. Try first with 3,3V)
GND	| GND
5	| RS
18	| E
23	| R/W

**Encoder**

ESP32	| Encoder
--------|---------
+3.3V	| 5V/VCC
GND	| GND
32	| Key
34	| S2
35	| S1

**MAX31856** (default in this fork)

Same HSPI bus and CS pins as the MAX31855 below, but the MAX31856 is written to as well, so **SDI must be wired to GPIO13**.
Set the thermocouple type in `PIDKiln.h` (`TC_A_TYPE`, `TC_B_TYPE`). Don't put a pull-up on MISO (GPIO12 is a strapping pin).

EPS32	| MAX31856 A / B
--------|---------
+3.3V	| VIN
GND	| GND
12	| SDO
13	| SDI
14	| SCK
27 / 15	| CS

**MAX31855** (legacy - comment out `TC_CHIP_MAX31856`)

Connected to one of three SPI on ESP32 - called HSPI (MOSI-13, MISO-12, CLK-14) CS-27/15
Add 10nF capacitor to thermocouple input pins - it's a must to have reliable readout.

EPS32	| MAX31855 A
--------|---------
+3.3V	| VCC
GND	| GND
12	| SO/DO (slave output/data output)
14	| SCK (clock)
27	| CS (chip select)

EPS32	| MAX31855 B
--------|---------
+3.3V	| VCC
GND	| GND
12	| SO/DO (slave output/data output)
14	| SCK (clock)
15	| CS (chip select)

**Relays**

ESP32	| SSR
--------|-------
GND	| GND
19**    | IN

ESP32   | EMR (SLA-05VDC-SL-C)
--------|----------------
GND     | GND
21      | IN
5-48V*  | VCC

(*) Do not connect 5V from ESP - use external source. This can be any 5V-48V power supply with around 1W power.

(**) For additional SSR relay (works simultaneously with first one) use PIN 22 - see documentation for explanation

**Power meter**

See the documentation for detailed instruction.

ESP   | 30A/1V
------|--------
3,3V  | 3,3V
GND   | GND
33    | most outside mini jack connector

**Alarm**

This ALARM_PIN goes HIGH when program ABORT is called (somethings wrong, or user triggered). You can connect this pin to buzzer or small relay to trigger some other action on failure.

ESP   | Relay/Buzzer
------|-------------
GND   | GND
26    | +3,3V

**Minimal configuration of PIDKiln**

![PIDkiln minimal wiring](https://raw.githubusercontent.com/Saur0o0n/pidkiln/master/Documentation/PIDKiln_Wiring-min.png)

**Standard configuration of PIDKiln**

![PIDkiln wiring](https://raw.githubusercontent.com/Saur0o0n/pidkiln/master/Documentation/PIDKiln_Wiring.png)

## Power consideration

Preferably you should power your PIDKiln device with regulated 5V. This way you can power ESP32 board through VIN (do not use VIN and USB at once!) pin and use 5V to directly power EMR relay (around 185mA) and LCD backlight (depends of brightness).
You could power board with just USB, but 5V output from my board (ESP32-Wrover TTGO with microsd) is too weak to handle EMR and LCD and most of other boards even do not have 5V out. You could also use VIN as 5V Vout (this pin should be connected directly to USB 5V output) - but then you are limited by USB output and how much board traces can handle.

## Installation

This is short version - for detailed one, please see [Wiki documentation](https://github.com/Saur0o0n/pidkiln/wiki/Hardware-assembly)

### Building (PlatformIO - recommended)

The build is fully pinned in `platformio.ini`: Arduino-ESP32 core 3.3.13 (pioarduino platform 55.03.313) and every library version.
CI (`.github/workflows/build.yml`) builds the firmware and the SPIFFS image on every push.

```
pip install platformio==6.2.0
pio run                  # build firmware
pio run -t upload        # flash firmware
pio run -t uploadfs      # flash SPIFFS image (web UI, etc/pidkiln.conf, programs) from data/
pio test -e native       # host unit tests for the safety logic in src/kiln (no board needed)
pio device monitor
```

No library edits are needed. The `TEMPLATE_PLACEHOLDER '~'` setting and `CONFIG_ASYNC_TCP_RUNNING_CORE=0` are global build flags in `platformio.ini`. A `static_assert` in `PIDKiln_http.ino` fails the build if the web server library was compiled with a different placeholder.

Before flashing:
- Open data/etc/pidkiln.conf and set your WiFi credentials and kiln parameters, then upload the SPIFFS image.
- For production use, disable serial debug in PIDKiln.ino (`#define DEBUG false`).
- Do not flash the binaries in `OTA_Install/`. They are upstream PIDKiln builds, not this fork.

### Building with Arduino IDE / arduino-cli (unsupported, not CI-tested)

The sketch still lives in the repo root, so it can be opened as an Arduino sketch. Clone it into a folder named `PIDKiln`.
- Install the same versions as `platformio.ini`: ESP32 core 3.3.13, ESP32Async/AsyncTCP 3.6.1, ESP32Async/ESPAsyncWebServer 3.12.1, PID 1.2.1, U8g2 2.36.18, Syslog 2.0.0, and (only for MAX31855 boards) [Saur0o0n/MAX31855](https://github.com/Saur0o0n/MAX31855) at commit acba885.
- The libraries must be compiled with `-DTEMPLATE_PLACEHOLDER=126 -DCONFIG_ASYNC_TCP_RUNNING_CORE=0 -DBOARD_HAS_PSRAM`.
  - With arduino-cli, pass `--build-property "compiler.cpp.extra_flags=..."` and the same for `compiler.c.extra_flags`.
  - In the IDE, put both lines in a `platform.local.txt` next to the core's `platform.txt`.
  - If the placeholder flag is missing, the build fails at the `static_assert`.
- Use the "ESP32 Wrover Module" board, with the default partition scheme and PSRAM enabled.

## Documentation

- Most of the documentation you can find on [PIDKiln github page](https://github.com/Saur0o0n/pidkiln/wiki) - so please use it
- Some less formal updates information and step by step instructions will be on [my webpage](https://adrian.siemieniak.net/portal/tag/PIDKiln/)

## Some future ideas

Almost all, what I had in mind is done.. so not much to write here :)
Perhaps...
- RTC clock for better timing and no Internet installations
- MQTT reporting
- HomeAssistant integration



