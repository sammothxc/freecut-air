# Freecut Air

Freecut Air is an open source project to replace the Cricut Expression's proprietary software stack. It combines a custom firmware for the Cricut itself (a fork of FreeExpression), a Python exporter that exports SVGs into self-contained .fcj (Freecut Job) files, and an ESP32-based wifi bridge that mounts inside the machine that runs a web UI for sending those jobs over the network to the cutter. Plug in the Cricut, open a browser, drop in a design, and cut.

Forked from https://github.com/thetazzbot/FreeExpression, which was originally forked from https://github.com/Arlet/Freecut.


## About the Cricut

> Cricut cutting machines can be had for about $50 or less on Craigslist. They contain two stepper motors, a moving solenoid powered knife holder that generates 12 volts to the solenoid using PWM. They typically contain wheels that control speed, pressure, and other settings (one of them is usually an optical encoder, the others are potentiometers), a display of sorts, and a keyboard that has a ton of fairly useless buttons with green LED backlights. Additionally, an onboard USB port and the Atmel ATMega1281 chip running at 16mhz provides all the horsepower you would need. The stepper motors are controlled by eight mosfets. So in reality, you get a fairly decent XY controller board with a PWM output for solenoid or laser control for cheap!


## PLEASE READ BEFORE FLASHING

**REPROGRAMMING THE CPU WILL PERMANENTLY ERASE YOUR ORIGINAL FIRMWARE. THERE IS NO WAY TO GET THE ORIGINAL FIRMWARE BACK OTHER THAN BUYING ANOTHER MACHINE.** 

- Original firmware cannot be copied from another machine as it has been
locked and cannot be read from the CPU
- Original firmware cannot be restored through any PC application used for normal firmware upgrades
- This firmware has only been tested on the machine that I have. It may not work on your machine. It may cause permanent damage, and it
will certainly void your warranty
- This firmware cannot read your original cartridges ever


## Cutting an SVG

Until the ESP32 bridge exists, jobs are sent straight over the cutter's USB port.

```
cd freecutjob-exporter
python3 -m venv .venv && .venv/bin/pip install -r requirements.txt

# SVG -> .fcj (speed 1-9, pressure 1-10); --preview draws it on a 12in mat
.venv/bin/python fcj-export.py design.svg -s 4 -p 5 --preview preview.svg

# power on, set HPGL mode, Load Paper, then:
.venv/bin/python fcj-send.py design.fcj
```

Every shape's outline is cut regardless of fill or stroke. Text must be converted to paths first. Run `fcj-export.py --help` for scaling, placement and overcut options.


## WiFi Bridge (ESP32-S3 SuperMini)

The bridge sits inside the cutter on the ATmega's second serial port, UART0. Its two lines are the ISP programming pins PDI/PDO, which come out on header **J5**, where the cartridge cable connects. The ESP32 serves a web page for dropping in `.fcj` files and streams them to the cutter with XON/XOFF flow control.

This needs the Freecut firmware from this repo: it listens on both the USB port (UART1) and J5 (UART0), taking input from one at a time, and sends its output to both. Firmware that only listens on UART1 won't see the bridge.

### Wiring

J5's original connections, from `docs/hackNotes.PDF` (page 5). Verify on your board with a continuity meter before connecting anything:

| J5 pin | Signal | ESP32-S3 SuperMini | Notes |
|---|---|---|---|
| 1 | PDO = PE1 = TXD0 (cutter sends), via 150 Ω R10 | GPIO5 (RX) | **Through a divider**: 1 kΩ in series, 2 kΩ to GND. The ATmega runs at 5 V; the ESP32 is not 5 V tolerant. Should read ~150 Ω to ATmega pin 3. |
| 4 | PDI = PE0 = RXD0 (cutter receives), via 150 Ω R12 | GPIO6 (TX) | 3.3 V is just above the ATmega's 3.0 V input-high threshold. Should read ~150 Ω to ATmega pin 2. |
| 6 | GND | GND | |
| 2 | VCC, via R11 | 5V, *only if R11 is a few ohms or less* | WiFi bursts draw up to ~350 mA. If R11 is larger, take 5 V from elsewhere on the board. |

Physical layout, from `docs/CricutExpressionISP.jpg` and `docs/CricutExpressionJtag.jpg` (board oriented as in those photos, J5 at the bottom edge). Pin 1 is top right and numbering runs right to left in pairs; this is inferred from the photos marking GND (pin 6) and VTref (pin 2), so confirm it with a meter:

```
 9   7   5   3   1      1 PDO/TXD0   3 SCK   5 RESET
10   8   6   4   2      2 VCC        4 PDI/RXD0   6 GND
```

If the cartridge cable plugs into J5, unplug it while the ESP32 is connected. Unplug the ESP32 from J5 while flashing the ATmega: the programmer uses the same pins. Pins are set in `esp32-firmware/platformio.ini`.

### Flashing and setup

```
cd esp32-firmware
pio run -t upload        # S3 over its USB-C port
pio device monitor       # optional: shows its address
```

On first boot (or when the saved network can't be reached) it starts an open access point, **Freecut-Setup**. Join it, open http://192.168.4.1, and enter your WiFi details under WiFi. After it restarts, it's at http://freecut.local.

The page has no login, so anyone on the same network can send cuts.


## Flashing


## Expression Firmware

### Command Language

Currently supports HPGL (HP Graphic Language): `IN`, `PU`, `PD`, plus `VS` (speed level 1–9) and `FS` (pressure level 1–10). Coordinates are in motor steps, 400 per inch. Speed and pressure set by a job stay in effect until the next job, the dials or the +/- keys change them.

Jobs are packaged as `.fcj` files; see [docs/fcj-format.md](docs/fcj-format.md).


### Keypad Key Functions

- On/Off : Powers the machine and executes carriage homing sequence.
- Move buttons : Moves the carriage and the media freely.
- Home (ResetAll) : Re-homes the carriage, media is assumed to be unloaded.
- Load Paper		 : Pulls in media or cutting mat about 1/2".
- Unload Paper	 : Moves the mat/media back to the loading point. 
- X,Y Offset (BackSpace): Sets the current X and Y position as location 0,0 for following cuts
- Cutter Down (Numeral 1) : Drops the cutter down. This only works when the media is loaded. Useful  for measuring actual cutting force with a scale.
- Cutter Up (Numeral 2)  : Moves the cutter away from the media.
- Cutting Speed	(Xtra2) : In conjunction with the +/keys the cutting speed can be chosen in 9 steps.
- Cutting Pressure (Xtra1) : In conjunction with the +/keys the cutting pressure can be adjusted in 9 steps.
- Letter H : HPGL language selection, (default)
- Letter G: G-code language selection, see file g-code.c for supported g-code tokens
- Stop: Aborts the currently cached cutting operations, but new data arriving from the PC will still trigger subsequent motion.


### Dials

- Dial Speed: 	Also adjusts the cutting speed and is used to read the cutting speed after power up. Only the mid range of the speed choices can be selected, use the +/keys to get all the way to the end.
- Dial Pressure: Also adjusts the cutting pressure and is used to read the initial pressure on power-up. Only the mid range of the pressure choices can be selected, use the +/keys for the full range.
- Dial Size:  Not used. The machine can cut up to 80"x12"wide.


### Media Lock

After the machine moves the media/carriage, there is a time of about 1 minute (depending on speed setting) where the motors stay engaged and you can not move the media/carriage by hand. After this timeout the motors go into standby and you can move carriage and media by hand. This timeout is useful so that one can cut the same shape multiple times and not loose registration - for thick material multi-cut.


### Legal

*Cricut is a trademark of PROVO CRAFT and this firmware is **not** a PROVO CRAFT product. This firmware was developed completely independently, without any documentation of PROVO CRAFT products, and without any and all original firmware. If you have problems with this firmware, do not consult PROVO CRAFT.

## License

Copyright 2026 sammothxc

Freecut Air is free software: you can redistribute it and/or modify it
under the terms of the GNU General Public License version 2.

Freecut Air is distributed in the hope that it will be useful, but WITHOUT
ANY WARRANTY; without even the implied warranty of MERCHANTABILITY
or FITNESS FOR A PARTICULAR PURPOSE. See the GNU General Public
License for more details.

You should have received a copy of the GNU General Public License
along with Freecut Air. If not, see http://www.gnu.org/licenses/.
