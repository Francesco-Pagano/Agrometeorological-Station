# Version 7 Extra: Bresser 7-in-1 Wireless Gateway (ESP32-S3 + RFM95W)

This extra iteration implements a standalone wireless receiver and telemetry gateway for **Bresser 7-in-1** weather stations, combining an **ESP32-S3** microcontroller with a **RFM95W (SX1276)** radio transceiver.

## Technical Specifications
- **MCU:** ESP32-S3 (`esp32-s3-devkitc-1`, 16 MB Flash, PlatformIO framework).
- **Radio Transceiver:** RFM95W (SX1276) driven via **RadioLib** in FSK mode (868.3 MHz, 8.21 kbps, NRZ encoding, LFSR-16 checksum verification, and BCD payload decoding).
- **Measured Parameters:** Air temperature, relative humidity, average wind speed, wind gust, vector-averaged wind direction, rainfall delta and cumulative total with spike filtering, illuminance, UV index, and sensor low-battery flag.
- **Offline Resilience:** Segmented FIFO storage queue on **LittleFS** with CRC-8 record integrity checks, RAM fallback buffer, and NVS state persistence to prevent data loss during Wi-Fi or MQTT broker outages.
- **Timekeeping & Supervision:** NTP synchronization with RTC RAM clock retention across software resets, hardware watchdog management, and automatic recovery routines for radio and Wi-Fi links.
- **Connectivity & OTA:** Asynchronous **ESP-IDF MQTT** client (QoS 1 with PUBACK confirmation) and automated HTTP/HTTPS **OTA** firmware updates with boot validation and rollback support.

## Folder Structure
- `code/`: PlatformIO configuration (`platformio.ini`), firmware source files (`main.cpp`, `bresser.*`, `mqtt_link.*`, `storage_queue.*`, `ota_updater.*`), and build scripts.
- `img/`: Image render of the electrical schematic.
- `v7_extra_ESP32-S3-RFM95W.pdf`: Complete electrical schematic of the ESP32-S3 + RFM95W hardware setup.

[Back to Home](../README.md)