# Indoor AQI node firmware

Firmware for an indoor air-quality node: a LOLIN D32 (ESP32) with a Sensirion SPS30 particle
sensor, a Sensirion SCD41 CO2 sensor and a Bosch BME680 (temperature, humidity, pressure, VOC/IAQ
via Bosch BSEC2). It measures once a minute, writes to InfluxDB 2.x on the local network, caches on
flash while the database can't be reached, and has a small built-in web interface (live readings,
Wi-Fi setup, settings, CO2 calibration, logs, firmware update).

It is part of a bigger project, the work-in-progress Helia display
([helia-firmware](https://github.com/alpha815/helia-firmware)), which is where the sensor data
gets displayed.

<p align="center"><img src="docs/images/image-1.jpeg" alt="The indoor node in its 3D-printed enclosure" width="480"></p>

Built with PlatformIO (pioarduino platform, Arduino-ESP32 3.x / ESP-IDF 5.5). Derived from the
outdoor AQI monitor firmware.

## Hardware

| Part | Connection |
|---|---|
| I²C bus | SDA GPIO21, SCL GPIO22, 100 kHz. Pull-ups to 3.3 V |
| SPS30 | I²C 0x69 (SEL to GND). 5 V supply |
| SCD41 | I²C 0x62 |
| BME680 | I²C 0x77 or 0x76 (probed) |
| Sensor power | GPIO4 (HIGH = on) switches all three sensors (TPS63020 buck-boost, 5 V) |
| Battery sense | VBAT → 100k/100k divider → GPIO35 |
| Status LED | GPIO5 (on-board, active-low) |

Pins are in `include/Board.h`. Keep the BME680 and SCD41 away from the board, the regulator and the
SPS30 exhaust; enclosure heat is corrected with the `t_offset` setting.

## Build and flash

1. Copy `include/Secrets.example.h` to `include/Secrets.h` (git-ignored) and fill it in. These are
   the defaults for a device with no stored settings; settings saved on the device take precedence.
2. Flash over USB:
   ```
   pio run -t upload
   ```
3. Later updates can go over Wi-Fi (the device keeps the new image only after 30 s of working
   Wi-Fi, otherwise it rolls back):
   ```
   pio run -e lolin_d32_ota -t upload --upload-port iaq-xxxxxx.local
   ```
   or upload `.pio/build/lolin_d32/firmware.bin` on the web Firmware page.

The BME680 IAQ output uses Bosch BSEC2, a proprietary precompiled library pulled in by
`lib_deps`; see its licence before distributing binaries.

## First setup

- With no Wi-Fi configured, or after Wi-Fi has been down for 2 minutes, the device opens a setup
  hotspot named `AQI-<location>-XXXXXX` (location tag, then the last 6 hex digits of the MAC), for
  example `AQI-indoor-4C7D38`; password `iaq-setup`. Join it and open http://192.168.4.1/. The
  password and the delay can be changed on the **Network** page; they apply at once (an open hotspot
  restarts with a new password).
- On the **Network** page, scan and pick the network. The device tries it straight away and saves
  it only if it connects; otherwise it returns to the previous one.
- On **Settings**, set the InfluxDB URL (an IP address is more reliable than a `.local` name), org,
  bucket, token and location.
- **Calibrate the CO2 sensor**: take the node outdoors (or to an open window), let it run for at
  least 3 minutes until the reading is steady, then press *Calibrate* on the **CO2 calibration** page (reference
  420 ppm by default). Repeat every 6–12 months. Automatic self-calibration is off by default: it
  only works in rooms that are regularly aired out to outdoor level, which a bedroom usually isn't.
- The IAQ value needs hours to days to calibrate (`iaq_acc` reaches 3); its state is saved and
  survives restarts.
- Once connected, the device is at `http://iaq-xxxxxx.local/`.

## Data

Every interval (default 60 s, aligned to the clock) the device writes one `air` point; every 5th
point also a `health` point. Tags: `dev` (MAC id), `loc` (location setting), `hw=sps-co2-bme`.

- `air`: `pm1`, `pm25`, `pm4`, `pm10` (µg/m³), `nc05`…`nc10` (#/cm³), `tps` (µm), `pm_n`,
  `pm_state` (`ok`, `skip_sched`, `err`), `co2` (ppm), `t_co2`, `rh_co2` (SCD41), `t`, `rh`, `dp`
  (°C, %, °C, BME680), `p` (hPa), `gas` (kΩ), `iaq`, `siaq`, `bvoc` (ppm), `iaq_acc` (0–3),
  `vbat` (V), `rh_hi`, `man`.
- `health`: `rssi`, `heap`, `heap_min`, `up`, `cache`, `boot`, `fw`, `sps_st`, `sens_rst`,
  `co2_cal`, `co2_asc`.

A field that was not measured is left out, never written as 0. While InfluxDB or Wi-Fi is
unavailable, points go to a 1 MB cache on flash (about 12 days) and are sent, oldest first, once
writes succeed again.

The clock comes from NTP (re-synced hourly). Without internet, the web page offers the browser's
time when it opens; the device takes it only if its clock isn't set or is more than 30 s off.

## Web interface

![Web interface: overview page with CO2, PM2.5 AQI and IAQ](docs/images/dashboard.png)

The page is built from `web/` and embedded in the firmware as `src/app/AppWebPage.cpp` (generated,
committed so the firmware builds without Node).

```
cd web
npm install
npm run mock                            # UI against a simulated device, http://localhost:5173/
npm run dev -- --device 192.168.1.61    # UI from source against a real device
npm run build                           # dist/ + src/app/AppWebPage.cpp, then rebuild the firmware
```

## Serial console (115200 baud)

`m` measure now · `s` status · `cfg` show settings · `set KEY VALUE` · `save` · `defaults` ·
`cal [PPM]` CO2 calibration · `clean` SPS30 fan cleaning · `bsec` / `bsec reset` BSEC status /
delete its stored state · `pwr` power-cycle the sensors · `flush` / `clear` the cache ·
`factory` (erase stored settings, keep the cache and sensor calibration) · `reboot` · `help`

## Tests

Host tests for the hardware-free parts (record codec, averaging, dew point, line protocol, cache):

```
pio test -e native
```

## Layout

| Path | Contents |
|---|---|
| `include/` | `AppDefault.h` (all defaults and limits), `Board.h` (pins), `Secrets.h` |
| `src/app/` | The application: plain C modules (`App*`), each with init/run |
| `lib/` | Reusable libraries: `DeviceCore` (Wi-Fi, time, OTA guard, uplink task), `DeviceWeb` (web server, JSON, log ring), `InfluxLite`, `PointCache`. Sensor drivers come from `lib_deps` |
| `web/` | Web interface source, build and dev tools |
| `test/` | Host unit tests |
| `partitions.csv` | Two 1.375 MB app slots (OTA), 1.125 MB LittleFS for the cache |
