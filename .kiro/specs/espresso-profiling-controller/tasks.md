# Implementation Plan: Espresso Profiling Controller

## Overview

The plan builds the host-testable pure logic first (profile model, ramps, PID, pump model, cutoff, JSON, safety checks), then the hardware drivers and the stores, then the control loop that ties them together, and finally the network layer, the dashboard and the top-level wiring. The language is C++ on the Arduino-ESP32 core 3.3.13, built with PlatformIO. Pure-logic modules have no Arduino includes so they also build in a native test environment with doctest and RapidCheck.

## Tasks

- [x] 1. Set up project structure and test harness
  - Create `platformio.ini` with an `esp32` environment pinned to Arduino core 3.3.13 and a `native` test environment
  - Create `src/`, `test/` and `data/` directories and add doctest and RapidCheck to the native environment
  - Create `src/types.h` with shared types: `SensorSnapshot`, `FaultCode`, `PhaseType`, `RampShape`, `ExitTrigger`
  - Add one trivial test that builds and runs under `pio test -e native`
  - _Requirements: 14.1, 14.2, 14.4_

- [x] 2. Profile model, ramp shaping and validation
  - [x] 2.1 Implement `profile.{h,cpp}` and `ramp.{h,cpp}`
    - Define `Profile` and `Phase` per the design data model
    - Implement ramp shapes (step, linear, ease-in, ease-out, ease-in-out) and `currentTarget`
    - Implement `exitTriggered` as an OR of triggers, last-phase handling, pause phase output of zero
    - Implement `validate` (1 to 16 phases, non-last phase needs an exit trigger, target limits) with errors that name the phase and limit
    - _Requirements: 2.1, 2.2, 2.3, 2.4, 2.5, 2.6, 2.7, 2.8, 2.9_

  - [ ]* 2.2 Write property test for ramp shaping
    - **Property 3: Ramp shaping stays within bounds and hits endpoints**
    - **Validates: Requirements 2.3**

  - [ ]* 2.3 Write property tests for exit triggers, last phase and pause
    - **Property 4: Exit-trigger evaluation is the OR of its triggers**
    - **Property 5: Last-phase exit ends the Shot**
    - **Property 6: Pause phases always output zero power**
    - **Validates: Requirements 2.5, 2.6, 2.7**

  - [ ]* 2.4 Write property tests for profile validation
    - **Property 7: Profile validation rejects a non-last phase with no exit trigger**
    - **Property 8: Profile validation rejects out-of-limit targets**
    - **Validates: Requirements 2.8, 2.9**

- [x] 3. PID, pump model and output computation
  - [x] 3.1 Implement `pid.{h,cpp}`
    - Derivative on measurement, integral clamp to `[iMin, iMax]`
    - _Requirements: 5.5, 5.6_

  - [ ]* 3.2 Write property tests for PID
    - **Property 15: Setpoint changes do not spike the derivative term**
    - **Property 16: Integral term never exceeds its configured anti-windup bounds**
    - **Validates: Requirements 5.5, 5.6**

  - [x] 3.3 Implement `pump_model.{h,cpp}`
    - `powerForFlow`, `powerForPressure`, `estimateFlow`
    - `updateGain` limited to 10 percent per update and to the configured range
    - Calibration eligibility check (steady portion of at least 10 s and no scale gap over 1 s)
    - Default gain and drip-lag reset values
    - _Requirements: 7.1, 7.2, 7.3, 7.4, 7.6, 7.7_

  - [ ]* 3.4 Write property tests for pump model learning
    - **Property 25: Pump-model gain learning is bounded, directional and range-clamped**
    - **Property 26: Calibration eligibility depends only on steady-portion duration and gap size**
    - **Validates: Requirements 7.2, 7.3, 7.4, 7.6**

  - [x] 3.5 Implement `control_math.{h,cpp}`
    - Per-tick output: PID plus Feed_Forward for pressure and flow phases, raw target for power phases, zero for pause
    - Clamp to 0 to 100 percent and apply the per-tick step limit across phase transitions
    - _Requirements: 5.2, 5.3, 5.4, 5.7, 5.8_

  - [ ]* 3.6 Write property tests for control math
    - **Property 13: Pressure and flow control converge toward setpoint** (simulated plant)
    - **Property 14: Power phases bypass PID correction**
    - **Property 17: Phase transitions respect the configured output step limit**
    - **Property 18: Pump output is always clamped to 0–100 percent**
    - **Validates: Requirements 5.2, 5.3, 5.4, 5.7, 5.8**

- [x] 4. Checkpoint - Ensure all tests pass
  - Ensure all tests pass, ask the user if questions arise.

- [x] 5. Predictive cutoff and drip-lag learning
  - [x] 5.1 Implement `predictive_cutoff.{h,cpp}`
    - `shouldCutoff` (never fires without a target yield), windowed Cup_Flow_Rate
    - Final_Yield settling logic (under 0.1 g change over 2 s, or 8 s timeout)
    - `updateDripLag` limited to 25 percent of the change per shot
    - _Requirements: 6.2, 6.3, 6.4, 6.5, 6.8_

  - [ ]* 5.2 Write property tests for cutoff, flow rate, settling and drip-lag
    - **Property 19: Predictive cutoff fires exactly when the yield formula is satisfied**
    - **Property 20: Cup flow rate matches the windowed rate of change**
    - **Property 21: Final-yield settling stops at the correct condition**
    - **Property 22: Drip-lag learning is bounded and moves in the correct direction**
    - **Validates: Requirements 6.2, 6.3, 6.4, 6.5**

  - [ ]* 5.3 Write property test for profiles without a target yield
    - **Property 24: Profiles without a target yield never trigger Predictive_Cutoff**
    - **Validates: Requirements 6.8**

- [x] 6. Profile JSON parsing and printing
  - [x] 6.1 Implement `profile_json_native.{h,cpp}` using ArduinoJson
    - Parse and print the native format, report the parse position on invalid JSON
    - Return the list of ignored unknown fields with the parse result
    - _Requirements: 4.1, 4.3, 4.5, 4.6_

  - [x] 6.2 Implement `profile_json_meticulous.{h,cpp}`
    - Parse and print the Meticulous format (stages, dynamics points, exit triggers)
    - List unmapped fields as ignored
    - _Requirements: 4.2, 4.4, 4.6_

  - [ ]* 6.3 Write property tests for JSON formats
    - **Property 10: Profile print/parse round trip, per supported format**
    - **Property 11: Invalid JSON is rejected with a parse position**
    - **Property 12: Unknown fields are preserved as an ignored-field list**
    - **Validates: Requirements 4.1, 4.2, 4.3, 4.4, 4.5, 4.6, 4.7**

- [x] 7. Checkpoint - Ensure all tests pass
  - Ensure all tests pass, ask the user if questions arise.

- [x] 8. Safety, pre-brew check and command gating
  - [x] 8.1 Implement `safety.{h,cpp}`
    - `runSafetyChecks`: over-pressure for more than 50 ms, electrical range fault for more than 100 ms, zero-cross silence over 50 ms while armed, max shot time
    - Fault state machine (none, latched, cleared-pending-recheck)
    - _Requirements: 9.1, 9.2, 9.3, 9.4, 9.6, 9.7_

  - [x] 8.2 Implement `prebrew_check.{h,cpp}`
    - Mains frequency 45 to 65 Hz, pressure at rest 0 to 1 bar and valid range
    - Scale connected and tare within plus or minus 0.5 g inside 3 s, only when the profile has a target yield
    - Return the name of the failing item
    - _Requirements: 8.1, 8.2, 8.3, 8.4, 8.5, 8.6, 8.7_

  - [x] 8.3 Implement `command_gate.{h,cpp}`
    - Accept start-shot, settings and update commands only with a valid token
    - Refuse shot start when a fault is latched, an update is running, or the pre-brew check fails
    - Refuse update while a shot is running
    - _Requirements: 9.6, 9.8, 10.2, 10.3, 11.10, 13.4, 13.5_

  - [ ]* 8.4 Write property tests for runtime safety
    - **Property 32: Sustained over-pressure trips the safety fault**
    - **Property 33: Sustained electrical-range fault trips the safety fault**
    - **Property 34: Sustained zero-cross silence while armed trips the safety fault**
    - **Property 35: Shot duration limit ends the Shot without exception**
    - **Validates: Requirements 9.1, 9.2, 9.3, 9.4**

  - [ ]* 8.5 Write property tests for the pre-brew check
    - **Property 27: Mains-frequency pre-brew check matches its bounds**
    - **Property 28: At-rest pressure pre-brew check matches its bounds**
    - **Property 29: Scale-connection check is required exactly when a target yield is set**
    - **Property 30: Tare verification matches its bounds and timeout**
    - **Property 31: Pre-brew check fails overall iff any item fails**
    - **Validates: Requirements 8.2, 8.3, 8.4, 8.5, 8.6, 8.7**

  - [ ]* 8.6 Write property tests for fault and command gating
    - **Property 37: A latched fault blocks all new Shots**
    - **Property 38: Fault clear permits new Shots only when the Pre-brew_Check subsequently passes**
    - **Property 39: Update and Shot requests are mutually exclusive**
    - **Property 44: Password-gated commands are accepted only with a valid token**
    - **Property 45: Shot-start commands are accepted only when the Pre-brew_Check passes**
    - **Validates: Requirements 9.6, 9.7, 10.2, 10.3, 13.4, 13.5**

- [x] 9. Hardware drivers (firmware target only)
  - [x] 9.1 Implement `pump_driver_hw.cpp` and `pump_driver.h`
    - Zero-cross interrupt with timestamp ring buffer, TRIAC firing delay from a hardware timer
    - `setPower` clamped to 0 to 100, ISR-safe `disarm`, disarmed at boot
    - Expose line frequency and time since last zero-cross
    - _Requirements: 5.8, 9.3, 9.5, 9.8_

  - [x] 9.2 Implement `pressure_sensor_hw.cpp` and `pressure_sensor.h`
    - Oversampled ADC read, linear calibration to bar, electrical-range check
    - _Requirements: 8.3, 9.2_

  - [x] 9.3 Implement `button_relay.{h,cpp}`
    - Non-blocking `pulse(durationMs)` with a default of 150 ms, driven from the control tick
    - Relay GPIO defaults to open at boot
    - Input pin that senses the physical brew button
    - _Requirements: 1.1, 1.2, 1.3, 1.4_

- [x] 10. Profile store
  - [x] 10.1 Implement `profile_store.h`, an in-memory fake and `profile_store_nvs.cpp`
    - Profile save, load, list, set active and load active with fallback to a built-in default Profile
    - Store at least 20 Profiles, Drip_Lag, Pump_Model gain, and a 20-entry Shot_Record ring buffer
    - Report success only after the write completes
    - _Requirements: 3.1, 3.2, 3.3, 3.4, 3.5, 4.8, 6.6, 7.5, 12.4_

  - [ ]* 10.2 Write property tests for the store using the in-memory fake
    - **Property 9: Active-profile selection round-trips through persistence**
    - **Property 43: Shot-record ring buffer retains exactly the most recent 20**
    - **Validates: Requirements 3.2, 3.3, 12.4**

- [x] 11. Scale client
  - [x] 11.1 Implement `scale_ble.cpp` and `scale_ble.h`
    - BLE connect to a paired scale, publish `(timestampMs, grams, connected)` into a mutex-protected snapshot
    - Tare command
    - _Requirements: 6.1, 8.5_

- [x] 12. Control loop
  - [x] 12.1 Implement `control_loop.{h,cpp}`
    - 100 Hz task on core 1 that reads sensors and runs safety checks first on each tick
    - Shot state machine: pre-brew check, relay pulse, phases, exit triggers, predictive cutoff, end of shot, relay pulse to stop
    - Zero pump output in the same tick that a shot ends, end the shot on a physical button press
    - Scale loss handling, post-shot settling, Drip_Lag and gain learning, Shot_Record persistence
    - Command slot drained each tick and a snapshot published for the network task, with no dependency on any client
    - _Requirements: 1.1, 1.2, 1.4, 1.5, 5.1, 5.9, 6.2, 6.4, 6.5, 6.7, 7.2, 8.1, 9.5, 9.8, 9.9, 9.10, 12.1, 12.2, 12.3, 13.6_

  - [ ]* 12.2 Write property tests for the control loop using fakes
    - **Property 1: Brew-button relay pulse matches configured duration**
    - **Property 2: Physical button press ends any active Shot**
    - **Property 23: Lost scale connection disables weight-based ending and flags the record**
    - **Property 36: Shot end always zeroes pump output in the same control tick**
    - **Property 41: Pump output is independent of Client connectivity**
    - **Property 42: Shot records persist regardless of client disconnects**
    - **Validates: Requirements 1.1, 1.2, 1.4, 6.7, 9.5, 12.2, 12.3**

- [x] 13. Checkpoint - Ensure all tests pass
  - Ensure all tests pass, ask the user if questions arise.

- [x] 14. Network layer
  - [x] 14.1 Implement `wifi_manager.{h,cpp}`
    - Join stored credentials with a 30 s timeout, fall back to an access point, advertise mDNS
    - _Requirements: 13.1, 13.2, 13.3_

  - [x] 14.2 Implement `web_server.{h,cpp}`
    - REST endpoints for profile CRUD, import and export, shot records, calibration reset, fault clear, tare, select profile, start and stop
    - WebSocket live snapshot at 5 Hz or more, plus pre-brew and fault notifications
    - Password-to-token auth and command validation through `command_gate`, errors that leave state unchanged
    - Serve dashboard assets from LittleFS
    - _Requirements: 3.4, 4.8, 7.7, 11.1, 11.4, 11.7, 11.8, 11.9, 11.10, 13.4, 13.5, 14.3_

  - [x] 14.3 Implement `ota_update.{h,cpp}` and register it in the web server
    - Disarm the pump and open the relay before any firmware write
    - Reject when a shot is running, refuse shots during an update, require auth, roll back on failure with the pump disarmed
    - _Requirements: 10.1, 10.2, 10.3, 10.4, 10.5_

  - [ ]* 14.4 Write property test for client command validation
    - **Property 40: Invalid client commands or Profiles are rejected without changing state**
    - **Validates: Requirements 11.10**

- [x] 15. Dashboard
  - [x] 15.1 Create the dashboard shell in `data/`
    - `index.html`, `app.js`, `style.css`, `manifest.webmanifest` and `sw.js`
    - Live shot view (pressure, flow, weight, power, phase, time), controls, pre-brew and fault display, shot record and graph
    - Resync on reconnect
    - _Requirements: 11.4, 11.5, 11.6, 11.7, 11.8, 11.9_

  - [x] 15.2 Add the profile editor to the dashboard
    - Create, edit, duplicate, delete, reorder, import and export profiles and phases
    - Target curve preview graph
    - _Requirements: 11.2, 11.3, 4.8_

- [x] 16. Final wiring and documentation
  - [x] 16.1 Wire everything in `main.cpp`
    - Start the control task on core 1, network and BLE on core 0, load the active profile, optional physical start input
    - _Requirements: 3.3, 12.5, 13.6_

  - [x] 16.2 Write `README.md`
    - Toolchain version, wiring, pin assignments, build and test commands, and a mains-voltage safety warning
    - _Requirements: 14.5_

- [x] 17. Final checkpoint - Ensure all tests pass
  - Ensure all tests pass, ask the user if questions arise.

## Notes

- Tasks marked with `*` are optional and can be skipped for a faster MVP
- Each task references specific requirements for traceability
- Property tests validate universal correctness properties, with at least 100 iterations each and a tag comment `Feature: espresso-profiling-controller, Property N`
- Requirements covered only by hardware or integration checks (5.1 jitter, 6.1 BLE rate, 9.9 watchdog, 10.4 rollback, 13.x Wi-Fi) are not automated in this plan

## Task Dependency Graph

```json
{
  "waves": [
    { "id": 0, "tasks": ["1"] },
    { "id": 1, "tasks": ["2.1", "3.1", "3.3"] },
    { "id": 2, "tasks": ["2.2", "2.3", "2.4", "3.2", "3.4", "3.5"] },
    { "id": 3, "tasks": ["3.6"] },
    { "id": 4, "tasks": ["4"] },
    { "id": 5, "tasks": ["5.1", "6.1"] },
    { "id": 6, "tasks": ["5.2", "5.3", "6.2"] },
    { "id": 7, "tasks": ["6.3"] },
    { "id": 8, "tasks": ["7"] },
    { "id": 9, "tasks": ["8.1", "9.1", "9.2", "9.3", "10.1", "11.1"] },
    { "id": 10, "tasks": ["8.2", "8.3", "8.4", "10.2"] },
    { "id": 11, "tasks": ["8.5", "8.6", "12.1"] },
    { "id": 12, "tasks": ["12.2"] },
    { "id": 13, "tasks": ["13"] },
    { "id": 14, "tasks": ["14.1", "14.2"] },
    { "id": 15, "tasks": ["14.3", "15.1"] },
    { "id": 16, "tasks": ["14.4", "15.2"] },
    { "id": 17, "tasks": ["16.1", "16.2"] },
    { "id": 18, "tasks": ["17"] }
  ]
}
```
