# Design Document

## Overview

The Espresso Profiling Controller is firmware for an ESP32 that sits between a user and an existing espresso machine's brew button. It closes an isolated relay to trigger the machine's own start/stop logic, drives a TRIAC-based pump stage along a user-defined multi-phase profile, reads brew pressure, and ends the shot on weight read from a Bluetooth Low Energy scale. A browser-based dashboard (installable as a PWA) served directly from the ESP32 provides profile editing, live monitoring and shot history, but the controller never depends on a connected client to run or stop a shot safely.

The design keeps the firmware small and flat:

- A fixed set of modules, each with one job (control loop, pump driver, pressure sensor, scale client, profile engine, profile store, safety supervisor, web server).
- Pure, host-testable logic (ramp shaping, PID, pump model, predictive cutoff, drip-lag learning, profile parsing/printing) separated from ESP32-specific I/O (ADC reads, TRIAC timing, BLE, Wi-Fi, flash).
- No RTOS abstractions beyond what Arduino-ESP32 already provides (FreeRTOS tasks via the Arduino scheduler); no custom task framework, no dependency injection framework, no class hierarchies beyond what's needed to separate pure logic from hardware drivers.

### Toolchain

- **Arduino core for ESP32**: pinned to **3.3.13** (espressif/arduino-esp32, based on ESP-IDF v5.5.6+), the current release on the mature 3.x line as of this writing. Source: [arduino-esp32 releases](https://github.com/espressif/arduino-esp32/releases/tag/3.3.13). A newer 4.0.0 release (ESP-IDF v6.1.1) exists but is a recent major-version jump; 3.3.13 is chosen for hardware maturity. The exact core version is recorded in `platformio.ini` (or `arduino-cli` `--fqbn`/core install command) and in the README per Requirement 14.5.
- **Build system**: PlatformIO is used to pin the exact core/toolchain version in a committed config file, satisfying Requirement 14.1. Arduino IDE remains usable for ad hoc builds but PlatformIO is the system of record for CI and reproducible builds.
- **Target board**: a generic ESP32 (dual-core, WROOM/WROVER class) module. No chip-specific peripherals beyond ADC, GPIO, and a hardware timer are required, so the design does not depend on S2/S3/C-series specifics.

## Architecture

### High-level component view

```mermaid
graph TB
    subgraph Hardware
        ZC[Zero_Cross_Detector]
        TRIAC[Pump_Driver / TRIAC]
        PS[Pressure_Sensor]
        BR[Button_Relay]
        PB[Physical Brew Button sense]
    end

    subgraph ESP32 Firmware
        CL[Control_Loop Task 100 Hz]
        SAFE[Safety Supervisor]
        PE[Profile Engine]
        PM[Pump_Model]
        PID[PID Controller]
        SC[Scale Client BLE]
        PSTORE[Profile_Store NVS/LittleFS]
        PARSE[Profile_Parser / Profile_Printer]
        WEB[Web Server HTTP/WS Task]
        WIFI[Wi-Fi / mDNS]
    end

    subgraph Client
        DASH[Dashboard PWA]
    end

    ZC --> CL
    PS --> CL
    PB --> CL
    CL --> TRIAC
    CL --> BR
    CL --> SAFE
    SAFE --> CL
    CL --> PE
    PE --> PID
    PID --> PM
    SC -->|weight 5+ Hz| CL
    CL --> PSTORE
    PSTORE --> PE
    PARSE <--> PSTORE
    WEB <--> PARSE
    WEB <--> PSTORE
    WEB <--> CL
    WIFI --> WEB
    WEB <-->|HTTP/WebSocket| DASH
```

### Task layout

Two FreeRTOS tasks (via Arduino's `xTaskCreatePinnedToCore`), plus the Arduino main loop used only for low-priority housekeeping:

1. **Control_Loop task** (Core 1, highest priority, time-critical): runs at 100 Hz (every 10 ms). Reads Zero_Cross_Detector phase timing, Pressure_Sensor ADC, latest BLE weight sample (written by the BLE task into a lock-free/mutex-protected buffer), evaluates the active Phase, runs PID + Feed_Forward, writes Pump_Driver output, evaluates Exit_Triggers, Predictive_Cutoff, and all safety cut-offs. Also toggles Button_Relay at shot start/end.
2. **Network task** (Core 0, lower priority): runs the HTTP server, WebSocket broadcast, BLE scale client, Wi-Fi management, and OTA update handling. Never writes directly to Pump_Driver; it only writes shot-start/stop *requests* and profile data into shared state that the Control_Loop task reads.

Shared state between tasks (active Shot state, latest sensor snapshot, requested commands) is protected by a small set of mutexes or, where single-word, by atomics. The Control_Loop task never blocks waiting on the Network task; a stalled network task cannot stall or starve the control loop (Requirement 13.6, 9.9).

### Why this split

- A single dedicated high-priority task for control satisfies the 100 Hz / ≤1 ms jitter requirement (5.1) without being blocked by HTTP/WebSocket/BLE processing.
- Keeping Wi-Fi/BLE/web on Core 0 and control on Core 1 follows the common ESP32 Arduino pattern and avoids contention on the radio stack's internal locks blocking the control path.
- The safety supervisor is not a separate task; it is a set of checks run inline at the top of every Control_Loop tick (over-pressure, sensor range, zero-cross presence, max shot time, watchdog feed). Running it as a separate task would add IPC latency on the safety path for no benefit, since the control loop already runs every 10 ms and all these checks are cheap.

### Build-time separation for host testing

Per Requirement 14.4, the following modules are written as plain C++ with no Arduino/ESP-IDF includes, compiled both into the firmware and into a host-side test binary (via CMake or PlatformIO's native test environment, using Catch2 or doctest plus a C++ property-based testing library):

- `ramp.{h,cpp}` — ramp shaping functions
- `pid.{h,cpp}` — PID with derivative-on-measurement and anti-windup
- `pump_model.{h,cpp}` — power↔flow/pressure model and gain learning
- `predictive_cutoff.{h,cpp}` — cutoff math and drip-lag learning
- `profile.{h,cpp}` — Profile/Phase data model and validation
- `profile_parser_native.{h,cpp}`, `profile_parser_<thirdparty>.{h,cpp}` — JSON parsing/printing (using a header-only JSON library such as ArduinoJson, which also compiles on a host)

Hardware-facing modules (`pump_driver_hw.cpp`, `pressure_sensor_hw.cpp`, `scale_ble.cpp`, `profile_store_nvs.cpp`, `web_server.cpp`) depend on Arduino/ESP-IDF APIs and are only compiled for the firmware target. Each has a thin interface (a struct of function pointers or a small abstract base class) so the pure control logic in `control_loop.cpp` can be exercised on the host with fakes, even though `control_loop.cpp` itself is not required to run outside the firmware.

## Components and Interfaces

### 1. Pump_Driver (`pump_driver_hw.cpp` / `pump_driver.h`)

- Interface: `void begin()`, `void setPower(float percent)` (0–100), `void disarm()`, `bool isArmed()`.
- Implementation: detects mains zero-cross via an interrupt on the Zero_Cross_Detector GPIO; schedules a TRIAC gate-fire delay (via hardware timer) proportional to desired power using a precomputed firing-angle table. `disarm()` immediately cancels any pending fire and forces the gate output low, independent of the last requested power — this is the function the safety supervisor calls, and it must be callable from an ISR-safe path.
- `setPower` is clamped to the configured 0–100 percent range (Requirement 5.8) at this layer as a last line of defense, in addition to the Control_Loop clamping.

### 2. Zero_Cross_Detector input

- A GPIO interrupt handler records the timestamp of each rising edge into a small ring buffer; the Control_Loop task derives line frequency and checks the "no pulse for >50 ms" safety condition (Requirement 9.3) and the 45–65 Hz Pre-brew_Check (Requirement 8.2) from this buffer. No separate task is needed.

### 3. Pressure_Sensor (`pressure_sensor_hw.cpp` / `pressure_sensor.h`)

- Interface: `float readBar()`, `bool inValidElectricalRange()`.
- Implementation: oversampled ADC read (e.g. 4–8 samples averaged) converted to bar via a linear calibration (`offset`, `scale`) stored in Profile_Store. `inValidElectricalRange()` flags readings outside the sensor's rated voltage/ADC-count window, independent of the 0–1 bar at-rest check used by Pre-brew_Check.

### 4. Button_Relay driver

- Interface: `void pulse(uint32_t durationMs)`, non-blocking (the Control_Loop schedules relay-open at `now + durationMs` and checks it each tick rather than calling `delay()`).
- On boot and on any reset, the GPIO driving the relay defaults to the open (off) state before `setup()` configures it as an output (Requirement 1.3), using a hardware pull-down/pull-up matched to the relay driver's active level so the relay is provably open during reset, not just after `setup()` runs.

### 5. Control_Loop (`control_loop.cpp` / `control_loop.h`)

Central orchestration, driven by a hardware timer/task delay for a steady 10 ms tick. Each tick:

1. Feed the task watchdog.
2. Read Pressure_Sensor, Zero_Cross_Detector status, latest Scale sample (via mutex-protected snapshot from the Network task).
3. Run safety checks (Requirement 9); if any trip, call `disarm()`, end the Shot, latch the fault, and skip steps 4–6.
4. If a Shot is active: ask the Profile Engine for the current target (via ramp shaping) for the active Phase; run PID + Feed_Forward (or raw power, for power Phases); write Pump_Driver output; evaluate Exit_Triggers and Predictive_Cutoff; advance Phase or end Shot as needed.
5. If a Shot just ended: begin the Final_Yield settling wait (Requirement 6.4) and, when settled, feed the Drip_Lag and Pump_Model learning functions and persist a Shot_Record.
6. Publish a snapshot (phase, pressure, flow estimate, weight, pump power, elapsed time) for the Network task's WebSocket broadcaster to consume (Requirement 11.4), without blocking on network I/O itself.

### 6. Profile Engine (`profile.cpp` / `profile.h`)

Pure logic. Holds the in-memory active `Profile`, current `Phase` index, Phase start time, and start/end interpolation endpoints for the active ramp. Exposes:

- `PhaseTarget currentTarget(const Profile&, int phaseIndex, uint32_t msIntoPhase)` — applies the Ramp_Shape (Requirement 2.3).
- `bool exitTriggered(const Phase&, const SensorSnapshot&, uint32_t msIntoPhase)` — ORs all configured Exit_Triggers (Requirement 2.5).
- `ValidationResult validate(const Profile&)` — enforces 1–16 Phases, non-last Phase must have ≥1 Exit_Trigger, targets within configured per-Phase-Type limits (Requirements 2.1, 2.8, 2.9), returning a specific Phase name/limit on failure.

### 7. PID (`pid.cpp` / `pid.h`)

Pure logic, no hardware access. `float update(float setpoint, float measurement, float dt)`:
- Derivative computed from `measurement`, not from the setpoint-minus-measurement error, so a setpoint step does not spike the derivative term (Requirement 5.5).
- Integral accumulation clamped to a configured `[iMin, iMax]` band (anti-windup, Requirement 5.6).
- Output is combined with `Pump_Model`'s feed-forward term by the Control_Loop before being clamped to 0–100 and rate-limited against the configured per-tick step limit (Requirement 5.7, 5.8).

### 8. Pump_Model (`pump_model.cpp` / `pump_model.h`)

Pure logic. `float powerForFlow(float targetFlow, float measuredPressure, float gain)`, `float powerForPressure(...)` (feed-forward direction), and `float estimateFlow(float power, float measuredPressure, float gain)` (used to compute Flow_Estimate every tick for flow Phases and for calibration). Also owns `updateGain(float meanEstimate, float meanCupFlow, float currentGain, GainLimits)` implementing the ≤10%-per-update, range-clamped gain learning (Requirement 7.3, 7.4).

### 9. Scale Client (`scale_ble.cpp` / `scale_ble.h`)

Runs on the Network task. Connects to a paired BLE scale (vendor-specific GATT service; the specific scale protocol(s) supported — e.g. Acaia/Decent-style Bluetooth protocols — are an implementation detail resolved during hardware bring-up and are out of scope for this document's data model, which only requires a weight sample with a timestamp at ≥5 Hz). Publishes `(timestampMs, grams, connected)` into a mutex-protected snapshot the Control_Loop reads. Independently computes nothing; all flow/cutoff/calibration math lives in the pure modules above, fed from this snapshot.

### 10. Predictive Cutoff & Drip-Lag (`predictive_cutoff.cpp` / `predictive_cutoff.h`)

Pure logic. `bool shouldCutoff(float currentWeight, float cupFlowRate, float dripLagSeconds, float targetYield)` implements `currentWeight + cupFlowRate * dripLagSeconds >= targetYield`. `float updateDripLag(float oldLag, float finalYield, float weightAtCutoff, float cupFlowRateAtCutoff, float smoothingMax)` computes the new learned lag with the ≤25%-of-change-per-shot smoothing (Requirement 6.5).

### 11. Profile_Store (`profile_store_nvs.cpp` / `profile_store.h`)

Wraps LittleFS (for Profile JSON blobs, Shot_Records) and/or NVS (for small scalars: active Profile id, Drip_Lag, Pump_Model gain). Interface: `bool save(const Profile&)`, `bool load(id, Profile&)`, `std::vector<ProfileSummary> list()`, `bool setActive(id)`, `bool loadActive(Profile&)`, `bool saveDripLag(float)`/`loadDripLag()`, `saveGain`/`loadGain`, `appendShotRecord`/`listShotRecords` (ring buffer capped at 20, Requirement 12.4). Writes are synchronous and confirmed before returning success (Requirement 3.5) — LittleFS write + `flush`/`close` completing is the success signal.

### 12. Profile_Parser / Profile_Printer (`profile_json_native.cpp`, `profile_json_meticulous.cpp`)

Two supported external JSON formats, chosen for being well-documented, widely used in the home-espresso community, and structurally compatible with this project's Phase model:

- **Native Controller format**: this project's own JSON schema, a direct serialization of the `Profile`/`Phase` data model below. Used for Profile_Store persistence and as the Profile_Printer's primary output format.
- **Meticulous profile format**: the JSON schema published at [MeticulousHome/espresso-profile-schema](https://github.com/MeticulousHome/espresso-profile-schema), which models a profile as `stages[]`, each with a `type` (pressure/flow/power), a `dynamics.points` curve plus `interpolation`, and an `exit_triggers[]` array with `type`/`value`/`comparison`/`relative` fields (confirmed against the repo's `example_profile.json`). Content was rephrased for compliance with licensing restrictions; see the source repository for the authoritative schema.

Both directions (`parse`, `print`) are implemented for both formats (Requirement 4.1–4.4). Fields with no equivalent in the Controller's Profile model (e.g. Meticulous's `display.accentColor`, `author`, `variables`) are preserved as an "ignored fields" list returned alongside the parsed Profile (Requirement 4.6), not silently dropped and not stored. A single shared internal `Profile`/`Phase` representation means `Profile_Printer` for one format and `Profile_Parser` for another compose freely for format conversion.

### 13. Web Server (`web_server.cpp` / `web_server.h`)

An HTTP server (e.g. ESPAsyncWebServer or the core `WebServer` library) serving:
- Static Dashboard assets (HTML/JS/CSS, manifest, service worker) from LittleFS or embedded flash (Requirement 14.3), built by a separate front-end build step (outside this firmware's scope) and copied into `data/` for upload.
- REST endpoints for Profile CRUD, import/export, Shot_Record listing, calibration reset, fault clear, Wi-Fi configuration.
- A WebSocket endpoint streaming the live Shot snapshot at ≥5 Hz while a Shot is active (Requirement 11.4), and broadcasting Pre-brew_Check/fault state changes.
- Simple password-gated auth (Requirement 13.4) — a shared-secret token issued after a password check, required on Shot-start, settings-change and firmware-update requests, checked on the Network task before any command is forwarded to the Control_Loop's command queue.

### 14. Safety Supervisor

Not a separate module/task but a checklist function `SafetyResult runSafetyChecks(const SensorSnapshot&, const ShotState&)` called first thing every Control_Loop tick, covering Requirements 9.1–9.4 and 9.9 (watchdog). On any failure it returns a fault code; the Control_Loop calls `Pump_Driver::disarm()`, ends the Shot, and latches the fault in a small state machine (`FaultState`: none → latched → cleared-pending-recheck → none), persisted only in RAM (faults do not need to survive a reboot, since reboot itself disarms until a fresh Pre-brew_Check passes, Requirement 9.8).

### 15. Pre-Brew Check (`prebrew_check.cpp`)

`PrebrewResult run(const SensorSnapshot&, const Profile&)`: sequentially checks line frequency, pressure-at-rest and electrical range, and — only when the Profile has a target yield — Scale connectivity and tare-settle within 3 seconds (Requirements 8.2–8.5, 8.7). Returns which specific item failed for Requirement 8.6's client-facing report.

## Data Models

### Profile / Phase (native in-memory and JSON model)

```json
{
  "id": "string (uuid)",
  "name": "string",
  "targetYieldGrams": 36.0,
  "dripLagOverrideSeconds": null,
  "phases": [
    {
      "name": "Preinfusion",
      "type": "flow",
      "targetStart": 0.0,
      "targetEnd": 4.0,
      "rampShape": "ease-in",
      "rampDurationMs": 1000,
      "exitTriggers": [
        { "type": "time", "comparison": ">=", "value": 25000 },
        { "type": "pressure", "comparison": ">=", "value": 3.0 }
      ]
    },
    {
      "name": "Extraction",
      "type": "pressure",
      "targetStart": 3.0,
      "targetEnd": 9.0,
      "rampShape": "linear",
      "rampDurationMs": 3000,
      "exitTriggers": [
        { "type": "weight", "comparison": ">=", "value": 36.0 }
      ]
    }
  ]
}
```

- `Phase_Type` ∈ {pressure, flow, power, pause}; `pause` ignores `target*` fields.
- `Ramp_Shape` ∈ {step, linear, ease-in, ease-out, ease-in-out}.
- `Exit_Trigger.type` ∈ {time, pressure, flow, weight}; `comparison` ∈ {>=, <=} (direction); `value` is the threshold in the trigger's natural unit (ms, bar, ml/s, g).
- Validation invariants (enforced by `Profile::validate`): `1 <= phases.length <= 16`; every phase except the last has `exitTriggers.length >= 1`; `targetStart`/`targetEnd` within configured per-Phase-Type limits.

### Shot_Record

```json
{
  "id": "string (uuid)",
  "profileId": "string",
  "profileName": "string",
  "startedAtMs": 1234567890,
  "durationMs": 28340,
  "finalYieldGrams": 36.2,
  "hadWeightData": true,
  "endReason": "exit_trigger | predictive_cutoff | max_time | user_stop | fault | button_press",
  "faultCode": null,
  "samples": [
    { "tMs": 0, "pressureBar": 0.1, "flowMlS": 0.0, "weightG": 0.0, "pumpPercent": 0, "phaseIndex": 0 }
  ]
}
```

`samples` is down-sampled (e.g. one entry per Control_Loop tick is too dense for 20 persisted shots; a 10 Hz decimation is used for storage, while the live WebSocket stream uses the full 5+ Hz requirement independently) to keep the ring buffer of 20 Shot_Records within flash budget.

### Calibration / Learned Parameters (persisted scalars)

```json
{ "pumpModelGain": 1.03, "pumpModelGainMin": 0.5, "pumpModelGainMax": 2.0,
  "dripLagSeconds": 2.4, "dripLagSmoothingMax": 0.25 }
```

### Runtime Shot State (in-memory only, not persisted)

`ShotState { active: bool, phaseIndex: int, phaseStartMs, shotStartMs, pumpPercent, armed: bool, faultCode: FaultCode, prebrewResult, endSettling: bool, settleStartMs }` — owned exclusively by the Control_Loop task; the Network task only reads a copied snapshot and writes a `requestedCommand` (start/stop/tare/clear-fault) slot that the Control_Loop drains each tick.

## Correctness Properties

*A property is a characteristic or behavior that should hold true across all valid executions of a system — essentially, a formal statement about what the system should do. Properties serve as the bridge between human-readable specifications and machine-verifiable correctness guarantees.*

This feature has a large pure-logic core (ramp shaping, PID, pump model, exit-trigger evaluation, predictive cutoff, drip-lag/gain learning, profile validation and JSON parsing/printing) that is well suited to property-based testing. Hardware- and network-dependent behavior (BLE throughput, Wi-Fi join/AP fallback, OTA rollback, real-time tick jitter, watchdog hardware response) is **not** property-tested; it is covered by integration tests and smoke tests in the Testing Strategy section instead.

### Property 1: Brew-button relay pulse matches configured duration

For any configured pulse duration, starting a Shot and ending a Shot SHALL each close the Button_Relay for exactly that configured duration.

**Validates: Requirements 1.1, 1.2**

### Property 2: Physical button press ends any active Shot

For any active Shot, in any Phase and at any elapsed time, a physical brew-button press SHALL end the Shot and Disarm the Pump_Driver.

**Validates: Requirements 1.4**

### Property 3: Ramp shaping stays within bounds and hits endpoints

For any Ramp_Shape, any start value, any end value and any elapsed time `t` within `[0, rampDuration]`, the computed target SHALL lie between `start` and `end` (inclusive), SHALL equal `start` at `t = 0`, and SHALL equal `end` at `t = rampDuration`.

**Validates: Requirements 2.3**

### Property 4: Exit-trigger evaluation is the OR of its triggers

For any set of Exit_Triggers and any sensor snapshot, a Phase SHALL be judged to exit if and only if at least one individual Exit_Trigger's condition is satisfied by that snapshot.

**Validates: Requirements 2.5**

### Property 5: Last-phase exit ends the Shot

For any valid Profile, when the Exit_Trigger(s) of the last Phase are satisfied, the Controller SHALL end the Shot rather than advance to a nonexistent Phase.

**Validates: Requirements 2.6**

### Property 6: Pause phases always output zero power

For any Phase of type pause, regardless of any target or ramp fields set on it, the computed Pump_Driver output SHALL be zero.

**Validates: Requirements 2.7**

### Property 7: Profile validation rejects a non-last phase with no exit trigger

For any Profile in which a non-last Phase has zero Exit_Triggers, validation SHALL reject the Profile with an error message naming that Phase.

**Validates: Requirements 2.8**

### Property 8: Profile validation rejects out-of-limit targets

For any Profile in which a Phase's target lies outside the configured limits for its Phase_Type, validation SHALL reject the Profile with an error message naming that Phase and the violated limit.

**Validates: Requirements 2.9**

### Property 9: Active-profile selection round-trips through persistence

For any set of stored Profiles and any selection among them, setting that Profile active and then loading the active Profile (including after a simulated restart) SHALL return the same Profile that was selected.

**Validates: Requirements 3.2, 3.3**

### Property 10: Profile print/parse round trip, per supported format

For all valid Profiles, printing a Profile into a supported format (native or Meticulous) and then parsing that output SHALL produce a Profile equivalent to the original.

**Validates: Requirements 4.1, 4.2, 4.3, 4.4, 4.7**

### Property 11: Invalid JSON is rejected with a parse position

For any corrupted JSON input (for example, a valid Profile document truncated or mutated at a random byte offset), the Profile_Parser SHALL reject the input and report a parse position.

**Validates: Requirements 4.5**

### Property 12: Unknown fields are preserved as an ignored-field list

For any valid Profile document with extra, unrecognized fields injected, the Profile_Parser SHALL successfully parse the recognized fields and SHALL list exactly the injected unknown field names as ignored.

**Validates: Requirements 4.6**

### Property 13: Pressure and flow control converge toward setpoint

For any pressure or flow Phase target and any simulated plant starting away from that target, repeated PID-plus-Feed_Forward control updates SHALL drive the simulated measured value's error toward zero (bounded and non-diverging) over simulated time.

**Validates: Requirements 5.2, 5.3**

### Property 14: Power phases bypass PID correction

For any power Phase target and any measured pressure or flow value, the computed Pump_Driver output SHALL equal the Phase target power exactly, independent of the measured values.

**Validates: Requirements 5.4**

### Property 15: Setpoint changes do not spike the derivative term

For any sequence of setpoint changes with the measured value held constant, the PID output SHALL NOT exhibit a discontinuity attributable to the derivative term at the instant of the setpoint change.

**Validates: Requirements 5.5**

### Property 16: Integral term never exceeds its configured anti-windup bounds

For any sequence of sustained error values fed into the PID over many ticks, and any configured `[iMin, iMax]` band, the accumulated integral term SHALL remain within that band at all times.

**Validates: Requirements 5.6**

### Property 17: Phase transitions respect the configured output step limit

For any pair of consecutive Phases and any configured per-tick step limit, the change in Pump_Driver output between any two consecutive ticks, including the tick at a Phase transition, SHALL NOT exceed that step limit.

**Validates: Requirements 5.7**

### Property 18: Pump output is always clamped to 0–100 percent

For any raw computed power value, including values outside `[0, 100]`, the Pump_Driver output written by the Control_Loop SHALL be clamped to `[0, 100]`, and SHALL equal the raw value when it is already within range.

**Validates: Requirements 5.8**

### Property 19: Predictive cutoff fires exactly when the yield formula is satisfied

For any current weight, Cup_Flow_Rate, learned Drip_Lag and target yield, the Controller SHALL end the Shot via Predictive_Cutoff if and only if `currentWeight + cupFlowRate * dripLag >= targetYield`.

**Validates: Requirements 6.2**

### Property 20: Cup flow rate matches the windowed rate of change

For any sequence of timestamped weight samples and any configured moving-window length, the computed Cup_Flow_Rate SHALL equal the weight change divided by the elapsed time over that window.

**Validates: Requirements 6.3**

### Property 21: Final-yield settling stops at the correct condition

For any sequence of post-shot weight samples, the settling wait SHALL stop and record Final_Yield at the first point where either the weight has changed by less than 0.1 g over the preceding 2 seconds, or 8 seconds have elapsed, whichever occurs first.

**Validates: Requirements 6.4**

### Property 22: Drip-lag learning is bounded and moves in the correct direction

For any prior Drip_Lag, Final_Yield and weight-at-cutoff, the updated Drip_Lag SHALL move toward the value implied by this Shot's data, by at most 25 percent of the full difference in a single update.

**Validates: Requirements 6.5**

### Property 23: Lost scale connection disables weight-based ending and flags the record

For any in-progress Shot and any point at which the Scale disconnects, the Controller SHALL disable weight-based Exit_Triggers and Predictive_Cutoff from that point onward, SHALL still end the Shot via the maximum-time cutoff or a time-based Exit_Trigger, and SHALL mark the resulting Shot_Record as having no weight data.

**Validates: Requirements 6.7**

### Property 24: Profiles without a target yield never trigger Predictive_Cutoff

For any Profile with no target yield and any stream of weight and flow data during the Shot, Predictive_Cutoff SHALL never end the Shot.

**Validates: Requirements 6.8**

### Property 25: Pump-model gain learning is bounded, directional and range-clamped

For any mean Flow_Estimate, mean Cup_Flow_Rate, current gain and configured gain range, the updated Pump_Model gain SHALL move toward the value that would make the estimate match Cup_Flow_Rate, by at most 10 percent of the current gain in a single update, and SHALL remain within the configured `[gainMin, gainMax]` range.

**Validates: Requirements 7.2, 7.3, 7.4**

### Property 26: Calibration eligibility depends only on steady-portion duration and gap size

For any Shot's timeline of Scale sample gaps and steady-portion duration, the Controller SHALL attempt Pump_Model calibration if and only if the steady portion is at least 10 seconds long and contains no gap longer than 1 second.

**Validates: Requirements 7.6**

### Property 27: Mains-frequency pre-brew check matches its bounds

For any measured mains frequency, the Pre-brew_Check's frequency item SHALL pass if and only if the frequency lies within `[45, 65]` Hz inclusive.

**Validates: Requirements 8.2**

### Property 28: At-rest pressure pre-brew check matches its bounds

For any pressure reading and electrical-range validity flag, the Pre-brew_Check's pressure item SHALL pass if and only if the reading lies within `[0.0, 1.0]` bar inclusive AND the electrical range is valid.

**Validates: Requirements 8.3**

### Property 29: Scale-connection check is required exactly when a target yield is set

For any Profile and any Scale-connected state, the Pre-brew_Check SHALL require the Scale to be connected if and only if the Profile has a target yield.

**Validates: Requirements 8.4**

### Property 30: Tare verification matches its bounds and timeout

For any post-tare weight-reading timeline, tare verification SHALL succeed if and only if a reading within `[-0.5, 0.5]` g occurs within 3 seconds of the tare request; otherwise it SHALL time out and block the Shot.

**Validates: Requirements 8.5, 8.7**

### Property 31: Pre-brew check fails overall iff any item fails

For any combination of individual Pre-brew_Check item results, the overall Pre-brew_Check SHALL fail if and only if at least one item fails, the Shot SHALL NOT start on overall failure, and the reported failure SHALL name an actually-failing item.

**Validates: Requirements 8.6**

### Property 32: Sustained over-pressure trips the safety fault

For any pressure-reading timeline and configured over-pressure limit, the Controller SHALL Disarm the Pump_Driver, end the Shot and latch a fault if and only if the pressure remains continuously above the limit for more than 50 ms.

**Validates: Requirements 9.1**

### Property 33: Sustained electrical-range fault trips the safety fault

For any electrical-range-validity timeline, the Controller SHALL Disarm the Pump_Driver, end the Shot and latch a fault if and only if the reading remains outside its valid electrical range continuously for more than 100 ms.

**Validates: Requirements 9.2**

### Property 34: Sustained zero-cross silence while armed trips the safety fault

For any Zero_Cross_Detector pulse timeline while the Pump_Driver is Armed, the Controller SHALL Disarm the Pump_Driver, end the Shot and latch a fault if and only if a gap between pulses exceeds 50 ms.

**Validates: Requirements 9.3**

### Property 35: Shot duration limit ends the Shot without exception

For any configured maximum Shot time and any elapsed-time sequence, the Controller SHALL Disarm the Pump_Driver and end the Shot if and only if elapsed time exceeds the configured maximum.

**Validates: Requirements 9.4**

### Property 36: Shot end always zeroes pump output in the same control tick

For any reason a Shot ends (Exit_Trigger, fault, max-time, user stop, button press), the Control_Loop tick that decides the Shot has ended SHALL also set Pump_Driver output to zero within that same tick.

**Validates: Requirements 9.5**

### Property 37: A latched fault blocks all new Shots

For any latched-fault state and any incoming Shot-start request, the request SHALL be refused and the Pump_Driver SHALL remain Disarmed, regardless of the request's content or timing.

**Validates: Requirements 9.6**

### Property 38: Fault clear permits new Shots only when the Pre-brew_Check subsequently passes

For any latched fault and any Pre-brew_Check outcome following a user clear request, new Shots SHALL be permitted if and only if the fault was cleared AND the Pre-brew_Check passes.

**Validates: Requirements 9.7**

### Property 39: Update and Shot requests are mutually exclusive

For any Shot-start request arriving while a firmware update is in progress, the request SHALL be refused; and for any firmware-update request arriving while a Shot is in progress, the request SHALL be rejected and the Shot SHALL continue with its state and Pump_Driver output unaffected by the rejected request.

**Validates: Requirements 10.2, 10.3**

### Property 40: Invalid client commands or Profiles are rejected without changing state

For any malformed command or invalid Profile payload sent by a Client, the Controller SHALL return an error response and the Controller's state (active Profile, Shot state) SHALL be unchanged before and after the request.

**Validates: Requirements 11.10**

### Property 41: Pump output is independent of Client connectivity

For any in-progress Shot and identical sensor data, the Pump_Driver output computed by the Control_Loop SHALL be identical whether all Clients are disconnected or connected.

**Validates: Requirements 12.2**

### Property 42: Shot records persist regardless of client disconnects

For any Shot timeline with a Client disconnect occurring at any point before Shot end, the resulting Shot_Record SHALL still be appended to the Profile_Store after the Shot ends.

**Validates: Requirements 12.3**

### Property 43: Shot-record ring buffer retains exactly the most recent 20

For any sequence of more than 20 completed Shots appended in order, the Profile_Store's Shot_Record listing SHALL equal exactly the last 20 Shot_Records in order, with the oldest evicted first.

**Validates: Requirements 12.4**

### Property 44: Password-gated commands are accepted only with a valid token

For any command in {start-shot, change-settings, update-firmware} and any auth-token state (valid, invalid, missing), the command SHALL be accepted if and only if the token is valid.

**Validates: Requirements 13.4**

### Property 45: Shot-start commands are accepted only when the Pre-brew_Check passes

For any Shot-start command and any Pre-brew_Check outcome, the command SHALL be accepted if and only if the Pre-brew_Check passes.

**Validates: Requirements 13.5**

---

## Error Handling

| Failure | Detection | Response |
|---|---|---|
| Profile_Store load failure on boot | `Profile_Store::loadActive()` returns an error | Load the built-in default Profile; notify connected Clients of the failure (Requirement 3.4) |
| Malformed/invalid imported JSON | `Profile_Parser` fails to parse or Profile fails validation | Reject with a specific error: parse position for invalid JSON (4.5), Phase name/limit for validation failures (2.8, 2.9); list ignored unknown fields rather than failing on them (4.6) |
| Over-pressure, electrical-range fault, zero-cross silence | Safety Supervisor checks each Control_Loop tick | Disarm Pump_Driver, end Shot, latch fault, report to Clients (9.1–9.3) |
| Max Shot time exceeded | Control_Loop elapsed-time check | Disarm Pump_Driver, end Shot (9.4) — no fault latch, Shot simply ends |
| Pre-brew_Check item failure | `prebrew_check.cpp` result | Refuse to start Shot, report failing item to Clients (8.6) |
| Tare not verified within 3 s | Tare-settle timer in Pre-brew_Check | Refuse to start Shot, report tare failure (8.7) |
| Scale disconnects mid-Shot | Network task marks `connected=false` in the shared snapshot | Disable weight-based Exit_Triggers/Predictive_Cutoff; continue on max-time/time-based Exit_Trigger; flag Shot_Record as having no weight data (6.7) |
| Watchdog / Control_Loop stall | Hardware watchdog timer independent of the Control_Loop task | Hardware-level Disarm of Pump_Driver (9.9) — this is the one safety path that cannot rely on the Control_Loop itself, since the Control_Loop is the thing that may have stalled; implemented as a hardware timeout (e.g. a retriggerable monostable or ESP32 task watchdog callback wired to force the TRIAC gate/relay driver lines low) |
| Firmware update requested mid-Shot | Network task checks Shot state before starting OTA | Reject the update request, continue the Shot unaffected (10.3) |
| Shot-start requested mid-update | Network task checks update-in-progress flag | Reject the Shot-start request (10.2) |
| OTA write/verify failure | ESP32 OTA partition validation | Roll back to previous firmware image, boot with Pump_Driver Disarmed (10.4) |
| Invalid/unauthenticated Client command | Web server auth and command validation | Return an error response; Controller state is left unchanged (11.10, 13.4) |
| Wi-Fi join failure | Join timeout (30 s) | Fall back to access-point mode for reconfiguration (13.3) |
| Wi-Fi/BLE task crash or restart | FreeRTOS task supervision | Control_Loop task is unaffected and continues ticking (13.6) |

All fault and error states are reported to connected Clients over the existing WebSocket/REST channel rather than a separate error-reporting path, keeping the web server as the single notification surface (Requirement 11.9).

## Testing Strategy

**Unit tests** cover specific examples, edge cases and integration points that are not well suited to randomized input, including:
- Boot-time initial state (Pump_Driver Disarmed before any Pre-brew_Check, Requirement 9.8)
- Ordering/sequencing guarantees verified with mocks: Pre-brew_Check before Button_Relay close (8.1), Profile_Store write before success is reported (3.5), import-then-save sequencing (4.8), OTA disarm/relay-open before any firmware write (10.1)
- Profile_Store load-failure fallback to the built-in default Profile (3.4)
- Calibration-reset restoring documented default gain and Drip_Lag (7.7)
- Representative auth-token acceptance cases for firmware updates (10.5)
- Front-end component/snapshot tests for the Dashboard (profile editor, preview graph, Shot_Record display, PWA manifest/service worker presence, reconnect-resync) — Requirements 11.2, 11.3, 11.5, 11.6, 11.7, 11.8, 11.9

**Property-based tests** cover the 45 correctness properties above, implemented with a C++ property-based testing library — **[RapidCheck](https://github.com/emil-e/rapidcheck)** (header-only, integrates with Catch2/doctest, runs on a host build with no ESP32 dependency) — against the pure-logic modules listed in "Build-time separation for host testing." Each property:
- Runs a minimum of 100 generated iterations.
- Is tagged with a comment referencing its design property, in the form:
  **Feature: espresso-profiling-controller, Property {number}: {property text}**
- Is implemented as a single RapidCheck property test (`RC_GTEST_PROP` or `rc::check`), not a hand-rolled loop.
- Uses lightweight simulated plant models (for Properties 13, 32–34) and in-memory fakes for Profile_Store/Scale/network state (for Properties 9, 37–39, 41–43) rather than real hardware, so the same property tests run in CI on a host build.

**Integration tests** (on real or closely simulated ESP32 hardware) cover behavior that depends on actual timing, radio stacks or OTA partitions and is not meaningfully exercised by randomized pure-logic input:
- Control_Loop tick rate and jitter (Requirement 5.1)
- BLE scale connection and sample rate (6.1)
- Dashboard HTTP/WebSocket serving and live-stream rate (11.1, 11.4)
- Wi-Fi AP fallback, join, and mDNS advertisement (13.1–13.3)
- Watchdog-driven hardware Disarm under a stalled Control_Loop task (9.9)
- Wi-Fi/BLE task crash resilience (13.6)
- OTA failure and rollback to the previous image (10.4)
- Profile_Store/NVS persistence of Profiles, Drip_Lag and Pump_Model gain across a simulated power cycle (3.1, 6.6, 7.5)
- Physical start-input triggering a Shot with the active Profile, where fitted (12.5)

**Smoke tests** (single execution, configuration/setup checks) cover:
- Button_Relay open state during reset (1.3)
- PWA manifest/service worker presence (11.6)
- Build configuration: pinned Arduino core version (3.3.13) matches documentation and builds successfully (14.1); Dashboard assets embedded or present in the LittleFS image (14.3); host-side pure-logic test target builds and runs without ESP32/Arduino dependencies (14.4)
- README documents toolchain version, wiring, pin assignments and the mains-voltage safety warning (14.5); module boundaries match the minimum set in Requirement 14.2, checked by code review

**Why PBT applies here**: unlike IaC or simple CRUD, this firmware's core (ramp shaping, PID, pump model, exit-trigger/safety-trip evaluation, predictive cutoff, drip-lag/gain learning, profile parsing/printing) is pure, input-driven logic with a large input space (arbitrary profiles, sensor timelines, timing sequences) where randomized testing finds edge cases that a handful of examples would miss — particularly around boundary conditions (exact threshold crossings, sustained-vs-transient fault conditions, round-trip fidelity across two JSON formats).

---

Research notes for the sections above:
- Arduino core for ESP32 release history and version pinning: [espressif/arduino-esp32 releases](https://github.com/espressif/arduino-esp32/releases), confirming 3.3.13 as the current release on the 3.x line (ESP-IDF v5.5.6+), chosen over the newer 4.0.0 (ESP-IDF v6.1.1) release for hardware maturity, per explicit user direction.
- Meticulous profile JSON structure: [MeticulousHome/espresso-profile-schema](https://github.com/MeticulousHome/espresso-profile-schema) and its `example_profile.json`, showing `stages[]` with `dynamics.points`/`interpolation` and `exit_triggers[]` with `type`/`comparison`/`relative`/`value`.
- A third format (Gaggiuino's `phases[]`/`stopConditions`/`globalStopConditions`, discussed at [gaggiuino discussion #350](https://github.com/Zer0-bit/gaggiuino/discussions/350)) was considered but not selected as the second supported format, in favor of Meticulous's more actively maintained, schema-documented format; Gaggiuino's format can be added later without changing the internal Profile model, since both parse into the same native representation.
- RapidCheck, a C++ property-based testing library integrating with Catch2/doctest for host-side test builds: [emil-e/rapidcheck](https://github.com/emil-e/rapidcheck).
