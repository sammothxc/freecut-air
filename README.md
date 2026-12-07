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
- The bridge's **Back up flash** (below) can save open firmware such as FreeExpression so you can go back to it, but not the original Cricut firmware, which is read-protected


## Cutting an SVG

Export the design to a `.fcj` job on your PC, then send it from the bridge's web page (see [Using the web page](#using-the-web-page)) or over the cutter's USB port:

```
cd freecutjob-exporter
python3 -m venv .venv && .venv/bin/pip install -r requirements.txt

# SVG -> .fcj (speed 1-9, pressure 1-10); --preview draws it on a 12in mat
.venv/bin/python fcj-export.py design.svg -s 4 -p 5 --preview preview.svg

# over USB instead of WiFi: power on, Load Paper, then
.venv/bin/python fcj-send.py design.fcj
```

Every visible shape's outline is cut regardless of fill or stroke; hidden layers, images and text are skipped, so convert text to paths first. The design is placed `--offset` (default 0.5in) from the mat's top-left corner. Run `fcj-export.py --help` for scaling, placement and overcut options.

**Speed and pressure come from the job.** The Freecut firmware applies the job's `-s`/`-p`, on the same scale as the keypad's +/- keys and the dials (speed 1–9, pressure 1–10; the display shows the number next to its bars). Vinyl sticker paper cuts well at pressure 4–5. You can still adjust either with the +/- keys while a job runs. Older FreeExpression builds ignore the job's values, so set them on the keypad there.


## WiFi Bridge (ESP32-S3 SuperMini)

The bridge sits inside the cutter on the ATmega's second serial port, UART0. Its two lines are the ISP programming pins PDI/PDO, which come out on header **J5**, where the cartridge cable connects. The ESP32 serves a web page for dropping in `.fcj` files and streams them to the cutter with XON/XOFF flow control.

This needs the Freecut firmware from this repo: it listens on both the USB port (UART1) and J5 (UART0), taking input from one at a time, and sends its output to both. Firmware that only listens on UART1 won't see the bridge.

### Wiring

Four signals connect the ESP32 to J5: two for serial (sending jobs) and two more that let the ESP32 also program the ATmega's flash, so the cutter firmware can be updated from the web page. The ATmega runs at 5 V and the ESP32 is **not** 5 V tolerant, so every signal goes through a **4-channel bidirectional level shifter** (the common BSS138 board): LV side to the ESP32's 3V3, HV side to the cutter's 5 V. A resistor divider isn't enough, because SCK and RST have to work in both directions.

| ESP32-S3 SuperMini | Shifter | J5 pin | Signal | Used for |
|---|---|---|---|---|
| GPIO11 | LV1 ↔ HV1 | 1 | PDO = PE1 = TXD0 | Serial from the cutter; ISP MISO |
| GPIO12 | LV2 ↔ HV2 | 4 | PDI = PE0 = RXD0 | Serial to the cutter; ISP MOSI |
| GPIO3 | LV3 ↔ HV3 | 3 | SCK | ISP clock. Left high-impedance otherwise, because the ATmega drives SCK for its display. |
| GPIO2 | LV4 ↔ HV4 | 5 | RST | ISP reset. Only ever pulled low; the cutter's pull-up holds it high. |
| 3V3 | LV | | | Shifter 3.3 V reference |
| | HV | 2 | VCC | Shifter 5 V reference |
| GND | GND | 6 | GND | |
| 5V | | 2 or 10 | VCC / VTref | Only to power the ESP32 from the cutter, and **never while USB-C is plugged in**: the SuperMini's 5V pin is its USB power line. Check that J5 can supply ~350 mA WiFi peaks first. |

TX/RX (GPIO43/44) are avoided because the ESP32's boot ROM prints on TX. Any other free GPIO works: the UART is routed through the GPIO matrix and ISP is bit-banged, so to rewire, change the pin numbers in `esp32-firmware/platformio.ini`. Without SCK/RST wired, jobs still work; only firmware flashing from the web page doesn't.

J5 physical layout, looking at the header with the notch at the top (tested on a working machine):

```
            ┌──┐ notch
  ┌─────────┘  └─────────┐
  │  1   3   5   7   9   │
  │  2   4   6   8   10  │
  └──────────────────────┘
 1 PDO  3 SCK  5 RST  7 N/A  9 N/A
 2 VCC  4 PDI  6 GND  8 N/A  10 VTref
```

If the cartridge cable plugs into J5, unplug it while the ESP32 is connected. To use an external programmer instead of the bridge, unplug the ESP32 from J5 first: they share the same pins.

### Flashing and setup

```
cd esp32-firmware
pio run -t upload        # S3 over its USB-C port
pio device monitor       # optional: shows its address
```

On first boot (or when the saved network can't be reached) it starts an open access point, **Freecut-Setup**. Join it, open http://192.168.4.1, and enter your WiFi details under WiFi. After it restarts, it's at http://freecut.local.

The page has no login, so anyone on the same network can send cuts, or update either firmware.

### Using the web page

1. Press **Load Paper** on the cutter with the mat in place.
2. Drop a `.fcj` file on the page. It's checked (header, size, checksum) and drawn on the mat as you load it: leading edge at the top, carriage home (blue dot) on the right, with a 1 inch grid measured from the mat's left and leading edges.
3. Press **Cut**. Cut lines turn green as they're sent; **Cutter says** shows anything the cutter prints. The job stays on the bridge across restarts, so you can cut it again.

**Stop** finishes the move being sent, lifts the blade where it is and stops. Leave the mat loaded and press **Resume** to carry on from the same point; **Cut** starts over from the beginning (it asks first). The cutter's own **Stop** key instead drops the moves it has already received.

### Updating the bridge over WiFi

The first flash has to be over USB. After that, once it's in the case:

- **From the web page:** under **Bridge firmware**, choose `freecut.bin` from an `esp32-fw/v*` release, or build with `pio run` and choose `esp32-firmware/.pio/build/supermini_s3/firmware.bin`. It's written to the spare app slot, verified, and only then booted, so a failed or interrupted upload leaves the old firmware running.
- **From PlatformIO:** `pio run -e supermini_s3_ota -t upload` (uploads to freecut.local; your PC's firewall must allow the bridge to connect back to it).

Both are refused while a job is being sent or the cutter is being flashed. WiFi settings and the loaded job are kept. If a new firmware can't reach your network, the bridge falls back to the **Freecut-Setup** access point as usual, but firmware that crashes at boot needs USB to recover.


## Flashing the Cutter Firmware

### From the WiFi bridge (easiest)

With the bridge wired to J5 as above, including SCK and RST:

1. Open http://freecut.local and, under **Cutter firmware**, press **Check connection**. It briefly resets the cutter and reports the chip's signature and fuses without changing anything. It should say ATmega1281, signature 0x1E9704.
2. Press **Back up flash** and download `cutter-backup.hex` when it's done (about 3 minutes; every page is read twice and must match). Flashing that file back restores the cutter exactly as it was. Erased pages are left out, so it's only as big as the firmware.
3. Press **Flash .hex…** and choose `freecut.hex`, either built with `make` in `freecut-firmware/` or downloaded from a `freecut-fw/v*` release. Confirm.
4. The bridge checks the chip and the whole file before erasing anything, then writes and verifies it, which takes about 40 seconds. The cutter restarts, its display shows **Freecut Air v0.1.0**, and the same line appears under **Cutter says**, which also confirms the J5 serial link.

The bridge never changes the fuses. If a flash fails partway, the cutter won't run until a flash succeeds, but programming doesn't depend on the old firmware, so just flash again.

### With an external programmer

The ATmega1281 is programmed over ISP through header J5 (layout above). Any AVR ISP programmer that avrdude supports will do: a USBasp, an AVRISP mkII, or an Arduino Uno running the ArduinoISP sketch. Note that J5 is **not** the standard 6- or 10-pin AVR ISP layout, so connect it with jumper wires. On the ATmega1281 the ISP data lines are PDI/PDO, not the MOSI/MISO pins:

| Programmer | J5 pin |
|---|---|
| MOSI | 4 (PDI) |
| MISO | 1 (PDO) |
| SCK | 3 (SCK) |
| RESET | 5 (RST) |
| GND | 6 (GND) |
| VCC / VTref sense | 10 (VTref) |

Power the cutter from its own supply while programming; don't power it from the programmer. If the ESP32 bridge or the cartridge cable is on J5, unplug it first.

Build, or download `freecut.hex` from a `freecut-fw/v*` release, then:

```
cd freecut-firmware
make

# check the connection and the chip (signature should be 0x1e9704)
avrdude -c usbasp -p m1281 -B 10

# write and verify
avrdude -c usbasp -p m1281 -B 10 -U flash:w:freecut.hex:i
```

Replace `usbasp` with your programmer (`avrispmkII`, or `arduino -P /dev/ttyACM0 -b 19200` for ArduinoISP). `-B 10` slows the ISP clock, which helps with long jumper wires.

**Don't change the fuses.** The machine already runs with them, and a wrong clock or SPIEN fuse can lock out ISP. To check them without changing anything: `avrdude -c usbasp -p m1281 -U lfuse:r:-:h -U hfuse:r:-:h -U efuse:r:-:h`.


## Releases

Pushing a tag makes CI build and publish a GitHub release:

- `freecut-fw/vX.Y.Z`: the cutter firmware, `freecut.hex`. Bump `VERSION` in `freecut-firmware/version.h` first.
- `esp32-fw/vX.Y.Z`: the bridge, `freecut.bin` (for **Update bridge**) plus `bootloader.bin` and `partitions.bin` for a first flash over USB. Bump `BRIDGE_VERSION` in `esp32-firmware/src/main.cpp` first.


## Expression Firmware

### Command Language

Currently supports HPGL (HP Graphic Language): `IN`, `PU`, `PD`, plus `VS` (speed level 1–9) and `FS` (pressure level 1–10). Coordinates are in motor steps, 400 per inch. Speed and pressure set by a job stay in effect until the next job, a dial being turned, or the +/- keys change them.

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

- Dial Speed: sets the cutting speed. Its 5 positions give levels 2, 4, 6, 8 and 9 (the maximum); the +/- keys reach the others.
- Dial Pressure: sets the cutting pressure. Its 5 positions give levels 2, 4, 6, 8 and 10. With the speed dial at its lowest position the pressure dial can't be read (see below), so pressure stays where it was.
- Dial Size: not used.

Turning a dial shows its new level on the display. A dial only changes a setting when it's turned (or at power-up), so a job's speed and pressure stay in effect until you touch the dial. The display shows each setting as five bars (two levels per bar) and its exact number.

On this Expression V1 board the dials only get power when PF1 is driven high, and they're chained: PF1 feeds the speed pot, whose wiper (ADC0) also feeds the pressure pot (wiper on ADC2). So speed is read from ADC0, using calibrated boundaries because the pressure pot loads it, and pressure is ADC2 / ADC0. Upstream FreeExpression assumed three independent pots on ADC0-2, which reads 0 on this board. Thanks to J.C. Nelson's [Dial Weirdness](https://hackaday.io/project/187535/log/211718-dial-weirdness) log for the PF1 clue.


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
