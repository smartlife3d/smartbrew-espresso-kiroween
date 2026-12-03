# Requirements Document

## Introduction

The Espresso Profiling Controller is an add-on for espresso machines that keep their own logic board and have a momentary brew button (for example Gemilai 3007L, Lelit Elizabeth/Mara/Victoria, Breville/Sage and Gaggia digital models). The controller replaces no machine function. The machine retains boiler control, the 3-way solenoid, autofill and safety cut-outs.

The controller adds three hardware elements: a TRIAC stage in the pump feed, a pressure transducer on the brew line, and an isolated relay across the brew button. The controller presses the brew button, runs the pump along a multi-phase pressure or flow profile, and stops the shot on weight from a Bluetooth scale. A web dashboard served by the controller provides profile editing and monitoring.

The firmware targets an ESP32 and is built with the Arduino framework using the latest stable Arduino core for ESP32 and its matching toolchain. The code base is kept small, with few modules and no unnecessary abstraction.

## Glossary

- **Controller**: The ESP32 firmware and hardware add-on described by this document.
- **Machine**: The host espresso machine, including its logic board, boiler control, 3-way solenoid, autofill and safety cut-outs.
- **Pump_Driver**: The TRIAC stage that regulates power delivered to the pump, using zero-cross detection for phase control.
- **Zero_Cross_Detector**: The input circuit that signals each mains zero crossing to the Controller.
- **Pressure_Sensor**: The pressure transducer on the brew line.
- **Button_Relay**: The isolated relay wired across the Machine brew button.
- **Scale**: A Bluetooth Low Energy coffee scale paired with the Controller.
- **Profile**: An ordered list of Phases with a name, target yield and optional metadata.
- **Phase**: One step of a Profile. A Phase has a type, a target, a ramp shape and zero or more exit triggers.
- **Phase_Type**: One of pressure, flow, power or pause.
- **Ramp_Shape**: The curve used to move from the previous target to the Phase target. One of step, linear, ease-in, ease-out and ease-in-out.
- **Exit_Trigger**: A condition that ends a Phase early. One of time, pressure, flow or weight, each with a comparison direction and threshold.
- **Shot**: One brew cycle from Button_Relay activation to the end of pump operation.
- **Control_Loop**: The 100 Hz task that reads sensors, evaluates the active Phase and updates Pump_Driver output.
- **PID**: Proportional-integral-derivative control with derivative on measurement.
- **Feed_Forward**: Pump power computed from the Pump_Model for the current target, added to the PID output.
- **Pump_Model**: A function that maps pump power and pressure to estimated flow rate and, inversely, flow or pressure target to pump power.
- **Flow_Estimate**: The flow rate in millilitres per second computed from the Pump_Model.
- **Cup_Flow_Rate**: The rate of weight change reported by the Scale, in grams per second.
- **Drip_Lag**: The weight in grams that reaches the cup after the Controller stops the pump.
- **Predictive_Cutoff**: Stopping the pump when current weight plus Cup_Flow_Rate times the learned Drip_Lag time equivalent reaches the target yield.
- **Final_Yield**: The weight in grams that is in the cup after dripping has stopped.
- **Pre-brew_Check**: The hardware self-check run before each Shot.
- **Armed**: The state in which the Pump_Driver is permitted to output power.
- **Disarmed**: The state in which the Pump_Driver output is forced off.
- **Dashboard**: The web application served by the Controller over HTTP and WebSocket, installable as a Progressive Web App.
- **Client**: A browser or installed PWA connected to the Dashboard.
- **Profile_Store**: Non-volatile storage on the Controller that holds Profiles and learned parameters.
- **Profile_Parser**: The component that reads external JSON profile formats into Profiles.
- **Profile_Printer**: The component that writes Profiles into external JSON profile formats.
- **Shot_Record**: The stored summary of a completed Shot.
- **Build_System**: The Arduino-based toolchain used to compile and flash the firmware.

## Requirements

### Requirement 1: Brew Button Actuation

**User Story:** As a home barista, I want the Controller to press the Machine brew button, so that the Machine starts and stops brewing through its own logic.

#### Acceptance Criteria

1. WHEN a Shot starts, THE Controller SHALL close the Button_Relay for a configurable pulse duration with a default of 150 ms.
2. WHEN a Shot ends, THE Controller SHALL close the Button_Relay for the same pulse duration to stop the Machine brew cycle.
3. WHILE the Controller is unpowered or in reset, THE Button_Relay SHALL remain open.
4. WHEN a user presses the physical brew button on the Machine during a Shot, THE Controller SHALL end the Shot and Disarm the Pump_Driver.
5. THE Controller SHALL leave boiler control, the 3-way solenoid, autofill and Machine safety cut-outs under the control of the Machine.

### Requirement 2: Profile Definition

**User Story:** As a home barista, I want multi-phase profiles, so that I can shape pressure and flow through the shot.

#### Acceptance Criteria

1. THE Controller SHALL support Profiles with 1 to 16 Phases.
2. THE Controller SHALL support the Phase_Types pressure, flow, power and pause.
3. THE Controller SHALL support the Ramp_Shapes step, linear, ease-in, ease-out and ease-in-out for each Phase, with a configurable ramp duration.
4. THE Controller SHALL support Exit_Triggers on time, pressure, flow and weight for each Phase.
5. WHEN a Phase has multiple Exit_Triggers, THE Controller SHALL end the Phase when any one Exit_Trigger condition is met.
6. WHEN the last Phase ends, THE Controller SHALL end the Shot.
7. WHEN a Phase of type pause is active, THE Controller SHALL hold Pump_Driver output at zero power.
8. IF a Profile has a Phase without any Exit_Trigger and that Phase is not the last Phase, THEN THE Controller SHALL reject the Profile with an error message that names the Phase.
9. IF a Profile contains a Phase target outside the configured limits for its Phase_Type, THEN THE Controller SHALL reject the Profile with an error message that names the Phase and the limit.

### Requirement 3: Profile Storage and Selection

**User Story:** As a home barista, I want to store and select profiles on the Controller, so that shots run without a Client.

#### Acceptance Criteria

1. THE Profile_Store SHALL persist at least 20 Profiles across power cycles.
2. WHEN a user selects a Profile, THE Controller SHALL set that Profile as the active Profile and persist the selection.
3. WHEN the Controller starts, THE Controller SHALL load the persisted active Profile.
4. IF the Profile_Store fails to load the active Profile, THEN THE Controller SHALL load a built-in default Profile and report the failure to connected Clients.
5. WHEN a Profile is saved, THE Profile_Store SHALL write the Profile before the Controller reports success.

### Requirement 4: Profile Import and Export

**User Story:** As a home barista, I want to import and export common JSON profile formats, so that I can share profiles with other tools.

#### Acceptance Criteria

1. THE Profile_Parser SHALL parse the native Controller JSON profile format into Profiles.
2. THE Profile_Parser SHALL parse at least one widely used third-party espresso profile JSON format into Profiles, with the specific formats selected during design.
3. THE Profile_Printer SHALL write Profiles into the native Controller JSON profile format.
4. THE Profile_Printer SHALL write Profiles into each third-party format that the Profile_Parser supports.
5. IF an imported file is not valid JSON, THEN THE Profile_Parser SHALL reject the file with an error message that gives the parse position.
6. IF an imported file contains a field that has no equivalent in the Controller Profile model, THEN THE Profile_Parser SHALL import the remaining fields and list each ignored field in the import result.
7. FOR ALL valid Profiles, parsing the output of the Profile_Printer SHALL produce a Profile equivalent to the original (round-trip property).
8. WHEN an imported Profile passes validation, THE Controller SHALL save the Profile in the Profile_Store.

### Requirement 5: Closed-Loop Control

**User Story:** As a home barista, I want accurate pressure and flow control, so that the shot follows the profile.

#### Acceptance Criteria

1. WHILE a Shot is in progress, THE Control_Loop SHALL execute every 10 ms with a jitter of at most 1 ms.
2. WHILE a pressure Phase is active, THE Control_Loop SHALL drive Pump_Driver output so that measured pressure follows the Phase target using PID plus Feed_Forward.
3. WHILE a flow Phase is active, THE Control_Loop SHALL drive Pump_Driver output so that the Flow_Estimate follows the Phase target using PID plus Feed_Forward.
4. WHILE a power Phase is active, THE Control_Loop SHALL set Pump_Driver output to the Phase target power without PID correction.
5. THE PID SHALL compute the derivative term from the measured value and exclude the setpoint change from the derivative term.
6. WHILE pre-infusion is in progress, THE PID SHALL hold the integral term from accumulating beyond its configured limit (anti-windup).
7. WHEN a Phase changes, THE Control_Loop SHALL transition between targets using the ramp of the new Phase without discontinuity in Pump_Driver output larger than the configured step limit.
8. THE Control_Loop SHALL limit Pump_Driver output to a configured range of 0 to 100 percent power.
9. THE Control_Loop SHALL run on the Controller without data from any Client.

### Requirement 6: Weight-Based Shot Stop

**User Story:** As a home barista, I want the shot to stop at my target yield, so that the output is repeatable.

#### Acceptance Criteria

1. THE Controller SHALL connect to a paired Scale over Bluetooth Low Energy and receive weight at a rate of at least 5 samples per second.
2. WHEN the Controller reaches the Predictive_Cutoff condition, THE Controller SHALL stop the pump and end the Shot.
3. THE Controller SHALL compute Cup_Flow_Rate from Scale samples over a moving window with a configurable length.
4. WHEN a Shot ends, THE Controller SHALL wait until Scale weight changes by less than 0.1 g over 2 seconds, or 8 seconds elapse, whichever comes first, and then record the Scale weight as Final_Yield.
5. WHEN a Shot has a valid Final_Yield, THE Controller SHALL update the learned Drip_Lag using the difference between Final_Yield and the weight at cutoff, with a smoothing factor that limits a single Shot to at most 25 percent of the change.
6. THE Profile_Store SHALL persist the learned Drip_Lag across power cycles.
7. IF Scale connection is lost during a Shot, THEN THE Controller SHALL end the Shot using the maximum-time cut-off or a time-based Exit_Trigger and mark the Shot_Record as having no weight data.
8. IF a Profile has no target yield, THEN THE Controller SHALL run the Shot without Predictive_Cutoff.

### Requirement 7: Self-Calibrating Flow Model

**User Story:** As a home barista, I want the flow estimate to correct itself against the Scale, so that flow Phases stay accurate as the machine ages.

#### Acceptance Criteria

1. THE Controller SHALL compute Flow_Estimate from the Pump_Model using Pump_Driver power and measured pressure.
2. WHEN a Shot has at least 10 seconds of continuous valid Scale data after the weight reaches 2 g, THE Controller SHALL compare the mean Flow_Estimate to the mean Cup_Flow_Rate over that steady portion and update the Pump_Model gain.
3. THE Controller SHALL limit a single calibration update to a 10 percent change of the Pump_Model gain.
4. THE Controller SHALL limit the Pump_Model gain to a configured range.
5. THE Profile_Store SHALL persist the Pump_Model gain across power cycles.
6. IF the steady portion of a Shot is shorter than 10 seconds or contains Scale data gaps longer than 1 second, THEN THE Controller SHALL skip calibration for that Shot.
7. WHEN a user requests a calibration reset, THE Controller SHALL restore the default Pump_Model gain and Drip_Lag.

### Requirement 8: Pre-Brew Hardware Check and Tare

**User Story:** As a home barista, I want the Controller to verify hardware before each shot, so that a failed part cannot cause an unsafe shot.

#### Acceptance Criteria

1. WHEN a Shot is requested, THE Controller SHALL run the Pre-brew_Check before closing the Button_Relay.
2. THE Pre-brew_Check SHALL verify that the Zero_Cross_Detector reports mains frequency between 45 Hz and 65 Hz.
3. THE Pre-brew_Check SHALL verify that the Pressure_Sensor reading is within 0.0 to 1.0 bar at rest and within its valid electrical range.
4. WHERE a Profile has a target yield, THE Pre-brew_Check SHALL verify that the Scale is connected.
5. WHERE a Profile has a target yield, THE Controller SHALL tare the Scale and verify that weight reads between -0.5 g and 0.5 g afterwards before starting the Shot.
6. IF any Pre-brew_Check item fails, THEN THE Controller SHALL not start the Shot and SHALL report the failed item to connected Clients.
7. IF the tare is not verified within 3 seconds, THEN THE Controller SHALL not start the Shot and SHALL report the tare failure.

### Requirement 9: Runtime Safety Cut-Offs

**User Story:** As a home barista, I want hard safety limits, so that faults cannot damage the machine or cause injury.

#### Acceptance Criteria

1. IF measured pressure exceeds the configured over-pressure limit (default 12 bar) for more than 50 ms, THEN THE Controller SHALL Disarm the Pump_Driver, end the Shot and latch a fault.
2. IF the Pressure_Sensor reading leaves its valid electrical range for more than 100 ms, THEN THE Controller SHALL Disarm the Pump_Driver, end the Shot and latch a fault.
3. IF the Zero_Cross_Detector produces no pulse for more than 50 ms while the Pump_Driver is Armed, THEN THE Controller SHALL Disarm the Pump_Driver, end the Shot and latch a fault.
4. IF a Shot runs longer than the configured maximum time (default 90 seconds), THEN THE Controller SHALL Disarm the Pump_Driver and end the Shot.
5. WHEN a Shot ends for any reason, THE Controller SHALL set Pump_Driver output to zero within 20 ms.
6. WHILE a fault is latched, THE Controller SHALL keep the Pump_Driver Disarmed and refuse new Shots.
7. WHEN a user clears a latched fault and the Pre-brew_Check passes, THE Controller SHALL permit new Shots.
8. WHEN the Controller boots, THE Pump_Driver SHALL be Disarmed until the Pre-brew_Check of a requested Shot passes.
9. WHILE the firmware watchdog or the Control_Loop task fails to run within 50 ms, THE Pump_Driver SHALL be Disarmed.
10. THE Controller SHALL enforce all safety cut-offs on the Controller without any Client input.

### Requirement 10: Safe Firmware Updates

**User Story:** As a home barista, I want firmware updates to be safe, so that an update cannot run the pump unexpectedly.

#### Acceptance Criteria

1. WHEN a firmware update starts, THE Controller SHALL Disarm the Pump_Driver and open the Button_Relay before writing any firmware data.
2. WHILE a firmware update is in progress, THE Controller SHALL refuse Shot requests.
3. IF a Shot is in progress when a firmware update is requested, THEN THE Controller SHALL reject the update request and continue the Shot.
4. IF a firmware update fails, THEN THE Controller SHALL boot the previous firmware image with the Pump_Driver Disarmed.
5. WHERE firmware updates are enabled, THE Controller SHALL accept updates only from an authenticated Client over the local network.

### Requirement 11: Web Dashboard

**User Story:** As a home barista, I want a dashboard on my phone or computer, so that I can edit profiles and watch shots.

#### Acceptance Criteria

1. THE Controller SHALL serve the Dashboard over HTTP on the local network without requiring internet access.
2. THE Dashboard SHALL provide a visual editor to create, edit, duplicate, delete, reorder, import and export Profiles and Phases.
3. THE Dashboard SHALL display a preview graph of the target curve of the selected Profile in the visual editor.
4. WHILE a Shot is in progress, THE Controller SHALL stream pressure, Flow_Estimate, weight, pump power, active Phase and elapsed time to each connected Client at least 5 times per second.
5. WHEN a Shot ends, THE Dashboard SHALL display the Shot_Record with Final_Yield, duration and the shot graph.
6. THE Dashboard SHALL provide a web app manifest and a service worker so that a Client can install the Dashboard as a PWA.
7. WHEN a Client reopens the Dashboard after a disconnect during a Shot, THE Dashboard SHALL display the current Shot state.
8. THE Dashboard SHALL provide controls to start a Shot, stop a Shot, select a Profile, tare the Scale, clear a fault and reset calibration.
9. THE Dashboard SHALL display the Pre-brew_Check results and latched faults.
10. IF a Client sends an invalid command or Profile, THEN THE Controller SHALL return an error message and keep the current state.

### Requirement 12: Operation Without a Client

**User Story:** As a home barista, I want shots to run without a connected phone or display, so that a dropped connection never changes the shot.

#### Acceptance Criteria

1. WHILE a Shot is in progress, THE Controller SHALL execute Profile Phases, interlocks and Predictive_Cutoff without Client input.
2. WHEN all Clients disconnect during a Shot, THE Controller SHALL continue the Shot with no change to Pump_Driver output.
3. WHEN a Client disconnects during a Shot, THE Controller SHALL retain the Shot_Record for later retrieval.
4. THE Controller SHALL store the most recent 20 Shot_Records in the Profile_Store.
5. WHERE a physical start input is fitted, THE Controller SHALL start a Shot with the active Profile when the input is activated.

### Requirement 13: Network Access and Security

**User Story:** As a home barista, I want the Controller reachable and protected on my home network, so that others cannot change profiles or run the pump.

#### Acceptance Criteria

1. WHERE no Wi-Fi credentials are stored, THE Controller SHALL start an access point for configuration.
2. WHEN Wi-Fi credentials are stored, THE Controller SHALL join the configured network and advertise a mDNS hostname.
3. IF the Controller fails to join the configured network within 30 seconds, THEN THE Controller SHALL start the access point for configuration.
4. THE Controller SHALL require a user-set password for commands that start a Shot, change settings, or update firmware.
5. THE Controller SHALL accept Shot-start commands only when the Pre-brew_Check passes.
6. IF a Wi-Fi or BLE task fails or restarts, THEN THE Control_Loop SHALL continue to run.

### Requirement 14: Build and Code Structure

**User Story:** As a maintainer, I want a small, current code base, so that the project is easy to build and understand.

#### Acceptance Criteria

1. THE Build_System SHALL compile the firmware with the latest stable Arduino core for ESP32 and its matching toolchain.
2. THE firmware SHALL consist of a small set of modules with one responsibility each, covering at minimum the Control_Loop, Pump_Driver, Pressure_Sensor, Scale client, Profile engine, Profile_Store, safety supervisor and web server.
3. THE Build_System SHALL produce firmware with the Dashboard assets embedded in flash or stored in a flash file system.
4. THE firmware SHALL implement Profile_Parser, Profile_Printer, ramp shaping, PID, Pump_Model, Predictive_Cutoff and Drip_Lag learning as pure logic that compiles and runs in a host-side test without ESP32 hardware.
5. THE project README SHALL document the toolchain version, wiring, pin assignments and a mains-voltage safety warning.
