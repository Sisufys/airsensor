# airsensor
An ESP32-C6 based air quality meter that uses SCD30 (CO2) and SPS30 (PM2.5, PM10) sensors from sensirion. Hardware and overall build design by me, software developed with AI assistance (claude).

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

![Picture of the device](gallery/front_2.jpg)

PCB design by me, as this is my first actual pcb design, lots of descisions were made to make the schematic and design simple. The schematic could use a lot of cleanup and restructuring, but it got the job done :D Also I wanted to be able to mill the PCB at my university fab lab, so the traces were made 0.4mm wide whenever possible and all vias are 1.1mm in diameter. Connections were chosen to avoid vias whenever possible, but some vias had to be used in the end anyway. Low temp solder paste had to be used with milled PCBs, which made the soldering process more difficult. I reflowed the ESP32-C6 module and the tps62162, and soldered the rest of the components by hand.

![Picture of pcb in kicad (pcb editor)](gallery/pcb_kicad.png)

(In actual pcb buttons go through the pcb to the other side, to make the end product thinner)
![Picture of pcb in kicad (3d viewer)](gallery/pcb_raytraced.png)

I wanted to showcase the electronics inside the build, so i chose to sandwich everything between two pieces of acrylic. I think this was a great way of designing a simple but interesting looking enclosure while avoiding 3d printing for visual reasons. Also since the device is an air monitor, the design should allow for airflow for the sensors to work properly.

There are some issues when considering the longevity of the device. The SCD30 (co2 sensor) should not be exposed to dust, which probably will cause drift co2 readings or other issues. One way to avoid dust buildup in the sensor would be to enclose it in some kind of mesh or fabric, but i have not done this at least yet. Also the WS2812B-2020 (addressable leds) should have some kind of bulk capacitor near power lines, which I forgot in the PCB design. The SPS30 holder needs a redesign, when designing it acoustics should also be taken into account if possible, as the sensor makes an audible whining sound.

## Repository layout

- [`firmware/`](firmware/) – ESP32-C6 firmware (ESP-IDF): sensors, e-paper display, status LEDs,
  Home Assistant over MQTT and a local web page. See [firmware/README.md](firmware/README.md).
- [`hardware/`](hardware/) – PCB design files.
- [`mechanical/`](mechanical/) – Mechanical design files.
- [`gallery/`](gallery/) – Pictures of the assembly and the device.
