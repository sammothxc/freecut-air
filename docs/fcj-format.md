# Freecut Job format (.fcj), version 1

A `.fcj` file is one cut job: a single line of JSON metadata followed by an HPGL
body written in the exact dialect the Freecut firmware executes. It is plain
UTF-8 text, so it can be read, diffed and edited by hand.

```
FCJ1 {"name":"star","speed":4,"pressure":6,...};
IN;
VS4;
FS6;
PU1200,0;
PD1452,780;
...
PU0,0;
```

Three programs touch it:

| Program | Role |
|---|---|
| `freecutjob-exporter` | Writes `.fcj` from SVG. |
| `esp32-firmware` | Reads the header for the web UI, then streams the body to the cutter. |
| `freecut-firmware` | Executes the body. Never needs to understand the header (see [Raw sending](#raw-sending)). |

## File layout

1. **Header line:** the 5 bytes `FCJ1 ` (the format magic and version, then one
   space), a JSON object, the byte `;`, then `\n`.
2. **Body:** every byte after that first `\n`, up to end of file.

Lines end in `\n`. Readers must also accept `\r\n`.

## Header

The JSON object must fit on one line and must not contain the byte `;`. Writers
escape any `;` inside a string as `;`. This is what makes the file safe to
send raw to the cutter.

| Key | Type | Required | Meaning |
|---|---|---|---|
| `name` | string | yes | Human-readable job name, shown in the web UI. |
| `speed` | int 1–9 | yes | Cutting speed level. 1 = slowest. Must match the body's `VS`. |
| `pressure` | int 1–10 | yes | Blade pressure level. 1 = lightest. Must match the body's `FS`. |
| `bounds` | [int ×4] | yes | `[xmin, ymin, xmax, ymax]` of all cut geometry (each `PD` endpoint and the `PU` point that starts each cut), in steps. |
| `cut_steps` | int | yes | Total pen-down travel in steps, for time estimates. |
| `body_bytes` | int | yes | Exact length of the body in bytes, to detect truncated uploads. |
| `body_sha256` | string | no | Lowercase hex SHA-256 of the body. |
| `created` | string | no | ISO 8601 timestamp. |
| `generator` | string | no | Program and version that wrote the file, e.g. `fcj-export 0.1`. |
| `source` | string | no | Original file name, e.g. `star.svg`. |

Readers must ignore keys they don't recognise, so later minor additions don't
need a new version. A change that old readers would get wrong bumps the magic to
`FCJ2`.

## Body

The body is a sequence of HPGL commands, one per line, each ending in `;`.
Version 1 allows exactly these:

| Command | Meaning |
|---|---|
| `IN;` | Initialise: pen up and move to the origin. Must be the first command. |
| `VS<n>;` | Speed level, 1–9. |
| `FS<n>;` | Pressure level, 1–10. |
| `PU<x>,<y>;` | Lift the blade and move to (x, y). |
| `PD<x>,<y>;` | Lower the blade and cut a straight line to (x, y). |

Rules:

- The body starts with `IN;`, then `VS` and `FS` with the header's values, before
  any `PU` or `PD`.
- `VS` and `FS` may appear again later to change settings partway through a job;
  the firmware applies them in order with the moves. The header records the
  values set at the start.
- Each `PU`/`PD` carries exactly one coordinate pair. (The firmware accepts
  several pairs per command, but one per line keeps the files easy to stream and
  diff.)
- Coordinates are integers in [Machine coordinates](#machine-coordinates). There
  is no `IP`, `SC`, arc or relative mode: curves are flattened to straight
  segments by the exporter.
- The body ends with `PU0,0;` so the blade is up and the carriage parked when the
  job finishes.

## Machine coordinates

Coordinates are raw stepper steps, which is not standard HPGL's 1016 units per
inch: the firmware doesn't scale its input.

| | Axis | Direction | Range |
|---|---|---|---|
| **X** | Media feed (along the mat) | 400 steps/inch, 0 at the leading edge | 0 – 32000 (80") |
| **Y** | Carriage (across the mat) | 400 steps/inch, 0 at the carriage home, which is on the **right** seen from the front | 0 – 4800 (12") |

(0, 0) is the current origin: the loaded mat's leading edge at the carriage
home, or wherever the user last set it with the X,Y Offset key. The firmware
drops any `PU`/`PD` with a negative coordinate or one outside these ranges, so
writers must keep every point inside them.

Holding the mat to load it, leading edge away from you, the mat's top-left
corner is (X 0, Y 4800). The exporter places SVG page coordinates so that the
SVG's top-left lands there and nothing is mirrored:

    X = svg_y            (down the page = further into the mat)
    Y = 4800 - svg_x     (across the page = away from the left edge)

Checked on hardware: the carriage home is on the right. Front-to-back placement
and the exact distance from home to the mat's left edge still need a measured
test cut.

## Raw sending

The ESP32 strips the header line and streams only the body. A `.fcj` file
can also be sent unchanged to the cutter over USB: the firmware skips an
unrecognised command up to the next `;`, and because the header has no `;`
inside its JSON and ends in one, the whole header line is skipped as a single
unknown command.

## Transport notes for senders

- The cutter's serial port runs at 9600 baud, 8N1, with XON/XOFF flow control
  and a 128-byte receive buffer. Senders must honour XOFF (0x13) and XON (0x11).
- At 9600 baud a typical `PD1234,4321;\n` line takes about 13 ms to send, which
  is faster than the cutter moves, so the link is not normally the bottleneck.
- The keypad's language setting must be HPGL (the default); in G-code mode the
  body is not understood.

## Firmware support

`VS` and `FS` need the Freecut firmware from this repository: the FreeExpression
firmware it was forked from ignores both, as well as swallowing the command that
follows `IN;`. Speed and pressure set by a job stay in effect afterwards until
another job, the dials or the +/- keys change them.
