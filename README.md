# airsensor
An ESP32-C6 based air quality meter that uses SCD30 (CO2) and SPS30 (PM2.5, PM10) sensors from sensirion. Hardware and overall build design by me, code developed with heavy AI assistance (claude).
![Picture of the device](gallery/front_2.jpg)
## Repository layout

- [`firmware/`](firmware/) – ESP32-C6 firmware (ESP-IDF): sensors, e-paper display, status LEDs,
  Home Assistant over MQTT and a local web page. See [firmware/README.md](firmware/README.md).
- [`hardware/`](hardware/) – PCB design files.
- [`mechanical/`](mechanical/) – Mechanical design files.
- [`gallery/`](gallery/) – Pictures of the assembly and the device.
