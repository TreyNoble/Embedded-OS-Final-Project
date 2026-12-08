# Nuclear Reactor Control Room Simulator

**Author:** Joseph Noble  
**University:** Florida Polytechnic University  
**Course:** Embedded Operating Systems  
**Date:** December 2026

## Project Deliverables

- [Video Demonstration (YouTube)](https://youtu.be/L1jWitdNFyM)
- [Final Project Report (PDF)](Embedded_OS_Final_Project_Report.pdf)

## Project Overview

This project is an interactive nuclear reactor control room simulator developed using an ESP32, FreeRTOS, and the Wokwi simulation environment. The system demonstrates embedded operating system concepts through an application involving concurrent operations, equipment failures, and emergency response mechanisms.

The operator can adjust reactor power and coolant flow, simulate a primary pump failure, activate backup cooling, and initiate an emergency shutdown. Real-time visual feedback is provided through an LCD, LED bar graphs, status indicators, and an RGB matrix representing the temperature distribution across the reactor core.

## Features

- Adjustable reactor power through simulated control rod insertion
- Adjustable primary coolant flow
- Dynamic reactor core temperature simulation
- RGB matrix temperature visualization
- Live LCD telemetry
- Primary coolant pump failure simulation
- Independent backup cooling system
- Manual interrupt-driven emergency shutdown (SCRAM)
- Automatic shutdown in response to overheating
- Residual heat simulation following shutdown
- Conditional system reset
- Timestamped event logging
- FreeRTOS task timing and deadline monitoring
- Optional computational stress testing

## Hardware Components

| Component | Quantity |
|---|---:|
| ESP32 DevKit | 1 |
| Potentiometer | 2 |
| Pushbutton | 2 |
| Slide switch | 2 |
| 20x4 I2C LCD | 1 |
| 8x8 WS2812 RGB LED matrix | 1 |
| 10-segment LED bar graph | 2 |
| 74HC595 shift register | 3 |
| Status LED | 4 |
| 220-ohm resistor | 24 |
| Breadboard | 2 |

All hardware was implemented and tested within Wokwi.

## FreeRTOS Architecture

The application consists of five concurrent tasks assigned different priorities according to their responsibilities.

| Task | Priority | Period | Responsibility |
|---|---:|---|---|
| Safety | 5 | 10 ms / Interrupt | Emergency shutdown and reset validation |
| Reactor | 4 | 100 ms | Reactor power and thermal simulation |
| Input | 3 | 20 ms | Reading operator controls |
| Display | 2 | 100 ms | Updating visual indicators and displays |
| Logging | 1 | 100 ms | Event logging and performance statistics |

All five application tasks execute on the same ESP32 processor core to demonstrate priority-based preemptive scheduling.

The application uses the following FreeRTOS mechanisms:

- **Input queue:** Communicates the latest operator inputs to the Reactor and Safety Tasks.
- **Event queue:** Transfers timestamped system events to the Logging Task.
- **Mutex:** Protects shared reactor state from conflicting accesses.
- **Task notification:** Allows the SCRAM interrupt to directly notify the Safety Task.
- **Periodic scheduling:** Maintains task execution intervals using `vTaskDelayUntil()`.

## Operator Controls

| Control | Function |
|---|---|
| Left potentiometer | Adjusts requested coolant flow |
| Right potentiometer | Adjusts control rod insertion |
| Left slide switch | Activates backup cooling |
| Right slide switch | Simulates primary pump failure |
| Left pushbutton | Initiates manual SCRAM |
| Right pushbutton | Requests reactor reset |
| Left LED bar graph | Displays reactor power |
| Right LED bar graph | Displays effective coolant flow |

### Status Indicators

| LED | Meaning |
|---|---|
| Green | Normal operation |
| Yellow | Equipment failure or elevated temperature |
| Red | Emergency shutdown active |
| Blue | Backup cooling active |

The LCD displays reactor status, power, coolant flow, average core temperature, maximum core temperature, and warning messages.

The RGB matrix displays the simulated temperature distribution, transitioning from blue at low temperatures to red at critical temperatures.

## Operating Instructions

### Starting the Reactor

The reactor initializes in a shutdown state.

1. Restore the primary coolant pump.
2. Fully insert the control rods using the right potentiometer.
3. Set coolant demand to at least 50%.
4. Press and briefly hold the reset button.
5. Gradually withdraw the control rods to increase reactor power.

### Simulating a Failure

1. Bring the reactor online and increase its power.
2. Activate the primary pump failure switch.
3. Observe the reduction in coolant flow and increasing core temperature.
4. Activate backup cooling or allow the reactor to reach its automatic shutdown threshold.
5. Restore cooling and observe the gradual thermal recovery.

### Emergency Shutdown and Recovery

A manual SCRAM can be initiated at any time using the emergency shutdown button. An automatic SCRAM occurs when the maximum simulated core temperature reaches 400 degrees Celsius.

A reset is accepted only when the following conditions are satisfied:

- Maximum core temperature is below 150 degrees Celsius.
- Primary coolant pump is available.
- Control rods are at least 95% inserted.
- Coolant demand is at least 50%.
- SCRAM button is released.

### Performance Monitoring

The serial monitor provides reactor telemetry, system events, task execution durations, deadline misses, and SCRAM response latency.

Entering `s` into the serial monitor toggles an artificial computational workload in the Display Task for optional stress testing.

## Reproducing the Project

1. Open [Wokwi](https://wokwi.com/).
2. Create a new ESP32 Arduino project.
3. Copy the contents of `sketch.ino`, `diagram.json`, and `libraries.txt` from this repository into the corresponding Wokwi files.
4. Install the Adafruit NeoPixel and LiquidCrystal I2C libraries if necessary.
5. Start the simulation.

## Repository Contents

| File | Description |
|---|---|
| `sketch.ino` | Complete Arduino C++ and FreeRTOS implementation |
| `diagram.json` | Wokwi hardware configuration and wiring |
| `libraries.txt` | Required Arduino libraries |
| `Embedded_OS_Final_Project_Report.pdf` | Final project report |
| `README.md` | Project documentation |

The demonstration video is available through the link in the Project Deliverables section above.

## Results

Functional testing demonstrated successful reactor power and coolant control, temperature visualization, equipment failure simulation, backup cooling, manual and automatic emergency shutdown, and conditional recovery.

The project demonstrates how FreeRTOS can organize concurrent embedded system operations through task prioritization, synchronization, interrupt handling, and intertask communication.

## Limitations

The reactor model is a simplified educational approximation rather than a validated physical model. Its equations, coefficients, and temperature thresholds were selected for interactive visualization.

The system was tested in a simulation environment rather than on physical hardware. Comprehensive real-time performance benchmarking was not conducted.

This project is intended solely as an educational demonstration of embedded operating system concepts.

## References

- [FreeRTOS Documentation](https://www.freertos.org/)
- [ESP32 Arduino Documentation](https://docs.espressif.com/projects/arduino-esp32/en/latest/)
- [Wokwi Documentation](https://docs.wokwi.com/)
- [Adafruit NeoPixel Library](https://github.com/adafruit/Adafruit_NeoPixel)

## Acknowledgements

This project was completed as part of the Embedded Operating Systems course at Florida Polytechnic University. 
