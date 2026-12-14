# The Sun today

What the Sun is doing today, on an M5Stack CoreS3: NASA's latest pictures of it, the flares it's giving off, its sunspots, where it is in its 11-year cycle, and what it's doing to radio.

![The Sun, Flares, Spots, solar cycle and Radio screens](docs/screens.png)

## What it does

- **Sun** shows NASA's Solar Dynamics Observatory (SDO) pictures, at most about 15 minutes old. Tap the picture for the next of five:
  - visible light, where sunspots show as dark dots;
  - far ultraviolet at 171, 304, 193 and 131 Angstrom, each showing gas at a different temperature: loops in the corona, the lower atmosphere and prominences, coronal holes, and flares.
- **Flares** shows the X-ray level from the GOES satellites for the last 6 hours, on the flare scale of A, B, C, M and X, each ten times the last. Below that:
  - the biggest flare of the last 24 hours;
  - how many C, M and X flares there were in the last 7 days;
  - NOAA's chance of an M or X flare today.
- **Spots** shows the sunspot number, and today's numbered sunspot regions marked on the visible picture. For each region it lists where it is, how many spots it has, and NOAA's chance of an M flare from it. Tap it for the solar cycle:
  - the monthly sunspot number since December 2008, when cycle 24 began, in grey;
  - the smoothed number in yellow, with cycle 25's peak (161 in October 2024);
  - NOAA's prediction to 2030 in blue, with its range, and when it expects the next low.
- **Radio** shows what the Sun is doing to radio:
  - NOAA's scales for flare radio blackouts (R), radiation storms (S) and geomagnetic storms (G);
  - the Kp index (5 or more is a geomagnetic storm, which upsets HF and makes GPS less accurate);
  - today's solar flux at 10.7 cm (the higher it is, the higher the HF bands that open);
  - the highest HF frequency being absorbed where you are, from NOAA's D-region absorption model (D-RAP).
- **Set** opens Setup. Back returns without changing anything.

M flares cause short radio blackouts on the day side of the Earth, and X flares bigger ones. A big flare often comes with a cloud of gas that can reach the Earth a day or two later and bring the aurora.

## Setup

The first time it starts, the board opens its own Wi-Fi network, `Sun-Today`. Scan the QR code on the screen or join it from your phone. Your phone shows the setup page as "Sign in to network". Fill in your Wi-Fi, your rough latitude and longitude (2 decimal places is plenty; south is negative), and your time zone. The location is used only for the radio absorption where you are, and stays on the board. Leave it blank and the board guesses it from your internet address.

If the board already knows a Wi-Fi network (from another app on the same Launcher), it joins it straight away and guesses the location and time zone from your internet address.

## How it works

- The pictures are SDO's 256 x 256 JPEGs, 13 to 17 KB each. SDO's server takes about 10 seconds to open a secure connection and then answers at once, so the board fetches all five over one connection.
- The X-rays, flares and sunspot data come as JSON and text from NOAA's [Space Weather Prediction Center](https://www.swpc.noaa.gov) (SWPC):
  - the X-ray flux, a reading a minute;
  - the list of the last 7 days' flares;
  - NOAA's space weather scales and today's flare chances;
  - the daily solar data, which gives the sunspot number for yesterday;
  - the sunspot regions, which NOAA updates each day;
  - the Kp index, a reading a minute, and the WWV message, which gives the day's solar flux;
  - D-RAP's table of the highest frequency absorbed, every 2 degrees of latitude and 4 of longitude;
  - the monthly sunspot numbers and NOAA's cycle prediction.
- The monthly numbers go back to 1749 and the file is 500 KB, so the board asks for only its last 40 KB (an HTTP range request), which reaches back to 2005.
- Regions are drawn by their latitude and longitude on the Sun as seen from the Earth, with east on the left. The small tilt of the Sun's axis towards or away from us is left out.
- The X-rays and radio data are fetched every 5 minutes, the pictures every 15, the flares every 30, the sunspots every 3 hours and the cycle once a day.

## The data

- SDO pictures: courtesy of NASA/SDO and the AIA, EVE and HMI science teams.
- X-ray, flare, sunspot, radio and prediction data: NOAA SWPC, in the public domain.
- Monthly sunspot numbers: SILSO, Royal Observatory of Belgium, Brussels (CC BY-NC 4.0), by way of NOAA SWPC.

NASA, NOAA and SILSO don't endorse this app. This repository holds only code, apart from the screenshots above.

## Checking it

Over USB serial, `stats` prints the readings, the regions, the cycle by year and the pictures' times. `fetch` fetches everything now, and `shot` sends the screen (`python3 tools/screenshot.py /dev/cu.usbmodem1101 out.png`). `tap X Y` touches it.

## Build

```bash
cd firmware
pio run -t upload
```

It is built to fit a 1.375 MB [Launcher](https://github.com/bmorcelli/Launcher) slot, and the build fails if it doesn't.

## Credits

- Pictures: [NASA Solar Dynamics Observatory](https://sdo.gsfc.nasa.gov).
- Data: [NOAA Space Weather Prediction Center](https://www.swpc.noaa.gov).
- Monthly sunspot numbers: [SILSO](https://www.sidc.be/SILSO/), Royal Observatory of Belgium.
- Location and time zone guess: [ip-api.com](https://ip-api.com).
- Setup page: [WiFiManager](https://github.com/tzapu/WiFiManager).

## Licence

MIT
