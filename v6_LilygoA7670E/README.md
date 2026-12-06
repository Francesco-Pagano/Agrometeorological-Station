# Version 6: Cellular 4G LTE, Multi-Sensor Station (LilyGO T-A7670E)

This iteration implements an autonomous field station based on the **LilyGO T-A7670E** development board, combining **4G LTE** cellular connectivity, sub-GHz wireless weather reception, and galvanically isolated **RS485** agricultural sensors.

## Technical Specifications
- **MCU & Cellular Modem:** LilyGO T-A7670E (ESP32 running at 80 MHz + integrated A7670E 4G LTE modem driven via **TinyGSM** with DTR sleep control, network time sync, and staged hardware reset recovery).
- **Wireless Weather Receiver:** **CC1101** transceiver on shared SPI bus operating at 868.3 MHz (17.24 kbps, WS3500 protocol decoding with CRC-8 and checksum validation) for temperature, humidity, average wind speed, gust, vector-averaged wind direction, rainfall, illuminance, and UV index.
- **Agricultural Sensors & Galvanic Isolation:** **Modbus RTU** (`ModbusMaster`) polling over UART2 for leaf wetness/temperature (`ID 1`) and soil moisture/temperature (`ID 2`), interfaced through a galvanically isolated **RS485** converter and powered via an isolated **B0505S-1W** DC-DC module to eliminate ground loops with the buried soil sensor.
- **Local Storage & Resilience:** **MicroSD** card logging with dual-file persistence: a binary FIFO transmission queue (`/queue_v3.bin`) with NVS cursor tracking and corrupted-sector recovery, alongside a readable `/history.csv` archive and a 3-hour RAM ring buffer fallback.
- **Telemetry & OTA:** Custom lightweight **MQTT** client (QoS 1 with PUBACK verification and retained diagnostic telemetry) supporting automatic failover between Wi-Fi hotspot and 4G LTE, exponential retry backoff, hardware watchdog (`180s`), and **ArduinoOTA** firmware updates.

## Folder Structure
- `code/`: PlatformIO configuration (`platformio.ini`), firmware source files (`main.cpp`, `main_app.h`, `modem_4g.h`, `storage_sd.h`, `config.h`), and credential template (`secrets_template.h`).
- `img/`: Image render of the electrical schematic.
- `v6_LilygoA7670E.pdf`: Complete electrical schematic.

[Back to Home](../README.md)