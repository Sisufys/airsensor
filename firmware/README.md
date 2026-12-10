# Air monitor (ESP32-C6, SCD30, SPS30, 2.9" e-paper)

Indoor air quality monitor that runs on an ESP32-C6. It shows CO2, temperature, humidity and
particulate matter on a black/white/red e-paper display, records history and integrates with
Home Assistant over MQTT. When Home Assistant is not reachable, the device serves its own web page.

## Features

- **Sensors**: Sensirion SCD30 (CO2, temperature, humidity) and SPS30 (PM1.0/2.5/4.0/10). The
  SPS30 runs in short bursts to keep its fan quiet, and cleans itself automatically once a week.
- **Display**: WeAct 2.9" BWR e-paper (SSD1680). Fast black/white partial refreshes, plus a full
  refresh every 15 min to clear ghosting. Seven screens: overview, dashboard with graph, 24 h
  climate, week, forecast, device info and settings. Night mode, and a dark mode (on, off, or
  automatic from sunset to sunrise).
- **Status LEDs**: 3 x WS2812B for system status, particles and CO2.
- **History**: 24 h in 30 s slots, 31 days hourly and 1 year daily. Kept in flash across reboots.
- **Home Assistant**: MQTT discovery for every sensor, setting and button. Weather can come from
  Home Assistant or from Open-Meteo.
- **Online services**: time zone and location from the public IP address (ip-api.com), and
  weather plus a 5-day forecast from Open-Meteo. Neither needs an account.
- **Local web page** at `http://<hostname>.local/`, served only while Home Assistant is
  unreachable. It has graphs and basic controls; a password-protected `/config` page holds the
  calibration and night-mode settings.

## Hardware

| Function | GPIO |
|---|---|
| I2C SDA / SCL (SCD30 at 0x61, SPS30 at 0x69) | 0 / 1 |
| E-paper BUSY / RES / DC / CS / SCL / SDA | 23 / 22 / 21 / 20 / 19 / 18 |
| WS2812B data (level-shifted to 5 V) | 7 |
| BOOT button | 9 |

The pins are defined in [main/main.c](main/main.c) (BOOT button: [main/display.c](main/display.c)).

**BOOT button**: a short press changes the graph scale on the dashboard, or returns to the home
screen from the other screens. A long press (0.8 s) goes to the next screen.

## Building

Requires [ESP-IDF](https://docs.espressif.com/projects/esp-idf/) 5.3 or newer (developed on 6.1).

```sh
idf.py set-target esp32c6
idf.py menuconfig      # "Air monitor" menu: Wi-Fi, MQTT, passwords, weather, time zone
idf.py build flash monitor
```

All credentials are set in `menuconfig` and stored in `sdkconfig`, which is not committed.
`sdkconfig.defaults` holds the non-secret project defaults. To start the configuration from
scratch, delete `sdkconfig`.

### Configuration (`Air monitor` menu)

| Option | Description |
|---|---|
| Wi-Fi SSID / password 1-3 | Up to three networks. The device joins the strongest one in range. Leave them all empty to run offline. |
| MQTT broker URI, user, password | Home Assistant Mosquitto broker. Leave the URI empty to run without MQTT. |
| Web config page admin password | Password for the `/config` web page. Leave it empty to disable that page. |
| Network name | mDNS / DHCP hostname (`http://<name>.local`). |
| Device ID | Used in MQTT topics (`airmon/<id>/...`) and Home Assistant unique IDs. |
| Time zone | POSIX TZ string. Leave it empty to detect the zone from the IP address. |
| Weather source | Open-Meteo (internet) or Home Assistant (MQTT). |
| Latitude / longitude / location name | For Open-Meteo. Leave them empty to locate the device from its IP address. |
| E-paper partial refresh test mode | Replaces the application with a display test. |

## MQTT

The base topic is `airmon/<device id>`.

| Topic | Direction | Content |
|---|---|---|
| `<base>/state` | out | Measurements and the graph scale (JSON, every 30 s) |
| `<base>/settings` | out, retained | Calibration, night mode, dark mode, screen |
| `<base>/diag` | out | Uptime, reset reason, memory, errors, network, firmware (every 5 min) |
| `<base>/availability` | out, retained | `online` / `offline` (last will) |
| `<base>/cmd/<name>` | in | Commands, e.g. `cmd/night_start` = `22`, `cmd/refresh` = `PRESS` |
| `<base>/weather` | in | `{"temp":..,"low":..,"high":..,"humidity":..,"cond":"<HA condition>","loc":".."}` (Home Assistant weather source only) |
| `<base>/forecast` | in | `{"days":[{"date":"YYYY-MM-DD","hi":..,"lo":..,"pop":..,"cond":".."}],"loc":".."}` (Home Assistant weather source only) |

Home Assistant discovers the entities automatically through `homeassistant/.../config`.

## Project layout

```
main/                   application
  main.c                start-up and pin assignments
  app_state.[ch]        shared state (mutex-protected) and small shared helpers
  sensors.c             SCD30 / SPS30 task: readings, recovery, commands
  history.c             24 h / hourly / daily history and its persistence
  display.c             display task: refresh policy, BOOT button, night and dark mode
  ui.c, ui_screens.c    screen rendering
  leds.c                WS2812 status LEDs (RMT, sub-frame dimming)
  net.c                 Wi-Fi, SNTP, MQTT and Home Assistant discovery, commands
  online.c              IP geolocation, time zone, Open-Meteo weather
  web.c, web/           local web page and its JSON API
  settings.c            user settings in NVS
  sun.c, tz_db.c        sun elevation (auto dark mode), IANA to POSIX time zone table
components/
  epd_2in9_bwr/         SSD1680 e-paper driver (full BWR and partial B/W refresh)
  gfx/                  drawing primitives and 1-bit bitmap fonts
  sensirion/            SCD30 and SPS30 I2C drivers
tools/
  gen_fonts.py          regenerates components/gfx/fonts.c (downloads the source fonts)
  gen_tz.py             regenerates main/tz_db.c from /usr/share/zoneinfo
partitions.csv          4 MB flash layout with a separate NVS partition for the history
```

## License

MIT License, see [LICENSE](LICENSE). The fonts in `components/gfx/fonts.c` (Montserrat and
Departure Mono, SIL Open Font License 1.1) and the e-paper partial refresh table adapted from
Waveshare keep their own licenses: see [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
