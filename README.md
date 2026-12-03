# SmartBrew Espresso Profiling Controller

ESP32 firmware that runs pressure/flow profiles on an espresso machine: it drives the vibratory pump through a TRIAC dimmer, reads a pressure transducer, and presses the machine's brew button through a relay. A web dashboard (served from LittleFS) and a BLE interface control it.

## Demo

[![SmartBrew demo video](https://img.youtube.com/vi/mfqGXwXcEuE/maxresdefault.jpg)](https://youtu.be/mfqGXwXcEuE)

▶️ Watch on YouTube: https://youtu.be/mfqGXwXcEuE

| Live shot view (simulation mode) | Profile editor and target curve |
|---|---|
| ![Live shot: pressure, flow, weight and pump power during a simulated shot](docs/images/dashboard-live.png) | ![Profile editor: phase settings and target pressure curve preview](docs/images/profile-editor.png) |

The live view shows a simulated shot of the built-in "Demo 1:2 (36 g)" profile: 3 bar pre-infusion, an eased ramp to 9 bar, then a linear decline to 6 bar. Pressure is blue, flow green and weight orange (g / 10). The editor draws the target curve from the same ramp shapes the firmware uses.

## ⚠️ DANGER: MAINS VOLTAGE

This project connects to **mains-powered** parts (pump, heater circuit, brew switch). Mains voltage can kill.

- Work only with the machine **unplugged**, and only if you are qualified to do so.
- The TRIAC dimmer and zero-cross detector must be **opto-isolated** from the ESP32. Never connect the ESP32 directly to mains.
- Use a relay or contacts rated for the brew-switch circuit, and enclose all mains wiring.
- Fuse the circuit and ground the machine chassis. Test the pressure limits of your pump, plumbing, and boiler before use.
- You build, install, and operate this at your own risk.

## Toolchain

- PlatformIO with the [pioarduino](https://github.com/pioarduino/platform-espressif32) platform, release `55.03.313`. This pins **Arduino core for ESP32 3.3.13** (ESP-IDF 5.5.6). See `platformio.ini`.
- Board `esp32-s3-devkitc-1` (ESP32-S3 N16R8: 16 MB flash, 8 MB octal PSRAM, `qio_opi`; USB CDC on boot), C++17, 115200 baud serial monitor.
- Libraries are fetched automatically: ArduinoJson 7.4.x, AsyncTCP and ESPAsyncWebServer (mathieucarbou forks).

## Flash and partitions

Target module: **ESP32-S3 N16R8** (16 MB flash). The firmware is about 1.5 MB. The build uses `default_16MB.csv`: two app slots of about 6.25 MB each (for OTA updates) and a LittleFS partition of about 3.4 MB that holds the dashboard in `data/`.

## Wiring

Pins are defined in `src/pins.h`, the only place to change wiring. Defaults for the ESP32-S3 N16R8 (GPIO 26-37 are used by flash and octal PSRAM; avoid 0, 3, 45, 46 and the USB pins 19, 20):

| Function | GPIO | Direction | Notes |
|---|---|---|---|
| Pump TRIAC gate | 4 | output | via opto-isolated TRIAC driver |
| Zero-cross detector | 5 | input | opto-isolated |
| Brew relay | 6 | output | active high; contacts in parallel with the machine's brew button |
| Brew button sense | 7 | input, pull-up | physical button, pressed = LOW |
| Pressure sensor | 1 | analog input | ADC1_CH0 (ADC2 conflicts with Wi-Fi) |
| Start input | -1 (disabled) | input, pull-up | optional momentary switch to GND; set a GPIO number to enable |

Pressure transducer: 0.5–4.5 V ratiometric, 0–16 bar, powered at 5 V. Scale its output to the ADC range with a divider of 10 kΩ over 20 kΩ (ratio 2/3). Readings outside 250–3050 mV at the ADC pin are treated as a sensor fault (open or shorted).

## Build, test, upload

```sh
pio run -e esp32                    # build firmware
pio run -e esp32 -t upload          # flash firmware
pio run -e esp32 -t uploadfs        # build and flash the LittleFS image from data/
pio device monitor                  # serial monitor
pio test -e native                  # host unit and property tests (doctest + RapidCheck)
```

Flash the filesystem (`uploadfs`) at least once, or the dashboard will not load. Later firmware updates can be sent over the air via `POST /api/update`.

## Simulation mode (no hardware)

The `esp32-sim` environment runs the real controller against a software machine model, so you can demonstrate the dashboard on a bare ESP32-S3 with nothing wired to it. The model simulates the pump curve, puck resistance and pre-infusion soak, pressure build-up, the mains zero-cross, and a connected scale with drip lag. No GPIO is driven.

```sh
./flash.sh -e esp32-sim -f          # firmware + dashboard, simulation build
```

On first boot it creates and selects a demo profile, "Demo 1:2 (36 g)": 3 bar pre-infusion, ramp to 9 bar, decline to 6 bar, with predictive cutoff at 36 g. The dashboard shows a yellow **SIMULATION** badge. Press Start to pull a simulated shot of about 25 s. Drip lag and pump gain learning run as they would on a real machine, so the cutoff gets closer to the target over a few shots.

`pio test -e native -f test_sim` runs the same simulated shot on the host.

## Network and web dashboard

- On boot the device joins stored Wi-Fi credentials. If it cannot connect within 30 s, it starts an access point named `SmartBrew-Setup`.
- The dashboard is at `http://smartbrew.local/` (port 80), or the device IP.
- Stored Wi-Fi credentials live in NVS (namespace `wifi`).

### Connecting to your home Wi-Fi

1. Join the `SmartBrew-Setup` hotspot and open `http://192.168.4.1/`.
2. Log in with the dashboard password.
3. In the **Wi-Fi** card, press **Scan**, pick your network (2.4 GHz only), enter its password and press **Save and connect**.
4. The controller restarts and joins your network. Switch your phone back to home Wi-Fi and open `http://smartbrew.local/`. The serial log also prints the assigned IP.

If the join fails for 30 s, the `SmartBrew-Setup` hotspot comes back so you can try again. **Forget network** clears the stored network and restarts into the hotspot. The API is `GET /api/wifi`, `GET /api/wifi/scan`, `POST /api/wifi {"ssid","password"}` and `POST /api/wifi/forget`.

### Default password and changing it

The dashboard password is **`smartbrew`**. Change it before connecting the controller to a network you do not fully trust. Logging in returns a token needed for every command except Stop, which is always allowed. After 5 failed logins, login is locked for 10 s.

The firmware reads the password from NVS (namespace `sb_cfg`, key `webpw`) and falls back to the build default when that key is empty. To change it:

- Set a new build default in `platformio.ini`, under `build_flags`: `-DSMARTBREW_DEFAULT_PASSWORD=\"your-password\"`. Then rebuild and upload.
- Or store a value under the NVS key `webpw` (namespace `sb_cfg`). The firmware has no screen for this yet.

An empty password means no one can log in, so commands are always refused.

## How I built this with Kiro

I built the whole project in [Kiro](https://kiro.dev) for Kiroween, using spec-driven development first and then chat sessions for hardware bring-up. The spec is committed in [`.kiro/specs/espresso-profiling-controller/`](.kiro/specs/espresso-profiling-controller/).

### 1. Requirements

I described the idea to Kiro: an add-on for machines that keep their own logic board, with a TRIAC on the pump, a pressure transducer, a relay across the brew button and a Bluetooth scale. Kiro turned it into [`requirements.md`](.kiro/specs/espresso-profiling-controller/requirements.md). It has 14 requirements with EARS-style acceptance criteria, covering the brew-button relay, profiles and phases, the Meticulous JSON format, PID and feed-forward control, predictive weight cutoff, pump-model learning, the pre-brew check, safety and faults, OTA updates, the dashboard, shot records, networking and the toolchain. I reviewed and edited it until the safety rules were what I wanted. Examples: over-pressure trips after 50 ms, the pump is disarmed at boot, and shots are refused while a fault is latched.

### 2. Design

From the requirements Kiro wrote [`design.md`](.kiro/specs/espresso-profiling-controller/design.md). It defines the module layout, a 100 Hz control task on core 1 kept apart from the network task on core 0, the data model, and the interfaces between modules. It also lists 46 numbered correctness properties, such as "the integral term always stays within its clamp" and "pump output is zero in the same tick a shot ends". The design keeps every piece of control logic as plain C++ behind small interfaces, so it can be tested on the host without an ESP32.

### 3. Task plan and execution

Kiro broke the design into [`tasks.md`](.kiro/specs/espresso-profiling-controller/tasks.md): 55 tasks in 17 groups, each linked to the requirements it covers, with checkpoints that build and run the tests. I used **Run all tasks**. Kiro queued the 28 required tasks in dependency order and handed each to a sub-agent. Independent tasks, such as the hardware drivers, the profile store and the safety module, ran in parallel. The checkpoints ran `pio test -e native` and `pio run -e esp32` between groups. The optional property-test tasks (marked `*`) are not implemented yet.

### 4. Bring-up on real hardware (chat sessions)

After the spec was done I moved to chat, with Kiro running PlatformIO, flashing the board and reading the serial log itself:

- **Flash script.** I asked for `flash.sh`, which picks the serial port.
- **Retargeting.** I said my board is an ESP32-S3 N16R8. Kiro moved the build to `esp32-s3-devkitc-1` with octal PSRAM and the 16 MB partition table, and reassigned pins away from the flash and PSRAM GPIOs.
- **Hotspot debugging.** My iPhone couldn't see the setup hotspot. Kiro added serial diagnostics and erased the flash. A Wi-Fi scan from the board showed the radio could receive. Lowering the transmit power to 8.5 dBm made the hotspot visible.
- **Simulation mode.** I asked for a demo that needs no hardware. Kiro wrote a hydraulic model of the pump curve, puck resistance, compliance and drip lag (`src/sim_machine.*`), plus a host test that pulls a full shot through the real control loop. That shot ends on the predictive cutoff at about 24 s and 38 g. The video and screenshots above were taken in this mode.
- **Home Wi-Fi setup.** Kiro added a Wi-Fi card to the dashboard and a serial console. It also fixed a login token that went stale after reboots. It watched the serial log while I saved my network and confirmed the board joined it.

### What worked well

- The spec made the large parallel run possible. Each sub-agent got a task with clear requirement references, and the checkpoints caught integration problems early.
- Keeping logic host-testable meant the control loop, safety rules and simulator could be checked on my Mac before anything was flashed.
- Kiro running the build, flash and serial monitor itself made hardware debugging a conversation instead of copy-paste.

