# airsensor
An ESP32-C6 based air quality meter that uses SCD30 (CO2) and SPS30 (PM2.5, PM10) sensors from sensirion. Hardware and overall build design by me, software developed with AI assistance (claude).
![Picture of the device](gallery/front_2.jpg)
## Features
- 2.9" BWR e-ink module
  - Custom partial refresh implemented
  - 7 different screens
- Sensirion SPS30
  - PM1, PM2.5, PM4, PM10
- Sensirion SCD30
  - CO2, relative humidity, temperature
- Saves CO2 and temperature history in flash over reboots
- Fetches weather data from open-meteo weather api, and time data from SNTP servers
- Connects to Home Assistant through MQTT
- When home assistant unreachable, hosts a local webpage on the connected WIFI network
## Repository layout

- [`firmware/`](firmware/) – ESP32-C6 firmware (ESP-IDF): sensors, e-paper display, status LEDs,
  Home Assistant over MQTT and a local web page. See [firmware/README.md](firmware/README.md).
- [`hardware/`](hardware/) – PCB design files.
- [`mechanical/`](mechanical/) – Mechanical design files.
- [`gallery/`](gallery/) – Pictures of the assembly and the device.
