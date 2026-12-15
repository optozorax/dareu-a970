# The optical sensor

DAREU calls the A970's sensor AIM. This page describes what the firmware does with it, over its SPI interface; [board.c](../firmware/board.c) is the code. Many of its registers behave as in the public [PMW3360 datasheet](https://asav.dev/pmw3360/files/pmw3360-datasheet.pdf), which is a useful reference, but the AIM is not that part: its product ID differs.

## Identity

| Register | Value on this unit | Meaning |
| --- | --- | --- |
| `00` | `40` | Product ID |
| `01` | `02` | Revision |
| `3f` | `bf` | Inverse product ID |
| `2a` | `0a` | ID of the uploaded program, `00` without one |

## SPI

SPI0 on PA4–PA7 at 1 MHz. A register write sends the address with bit 7 set, then the value, and waits 62 µs before releasing select and 150 µs after. A read sends the address, waits 140 µs, reads one byte and waits 17 µs after releasing select. `delay_us()` runs about 1.7 times longer than asked on this board, so these delays are generous.

## Power-up

1. Pulse select, write `5a` to `3a` (reset) and wait 50 ms.
2. Write `95`, then `15` to `3d`; read `02` to `06` once to clear motion.
3. Check the product ID: `40`.
4. Upload the program: `00` to `10`, `1d` to `13`, wait 10 ms, `18` to `13`, then hold select for a burst write to `62` (address `e2`) of the 4,094 bytes in [vendor/](../vendor/README.md). `2a` must then read `0a`.
5. Write `02` to `10` and set the CPI.

Without an uploaded program the sensor does not track at all: every motion report is zero. The program is not ours and is not covered by this repository's license; see [vendor/README.md](../vendor/README.md).

## Motion

Each millisecond the firmware writes `ff` to `50`, then reads a 12-byte burst from `50` with select held: motion, observation, X low and high, Y low and high, surface quality (SQUAL), sum, maximum and minimum of the pixels, shutter high and low. Bit 7 of the motion byte means new motion. X and Y are 16-bit counts; the firmware negates both, as the original firmware does. The rest goes into `sensor_report`.

## Settings

| Register | What | Values |
| --- | --- | --- |
| `0f` | CPI, and Y's CPI when `10` bit 2 is set | 50 × (code + 1) counts per inch |
| `10` | Configuration. Bit 2: X takes its own CPI from `2f` | `02` normally |
| `2f` | X's CPI while `10` bit 2 is set | As `0f`. Set bit 2 first: writing `10` copies the current CPI into `2f`. |
| `42` | Bit 7: angle snap | `00` or `80` |
| `63` | Lift distance | `02` low, `03` high |
| `3b` | Power down | `b6`, while the PC sleeps |

Measured on this unit: with angle snap, near-horizontal strokes along a guide gave 0.00° instead of 0.47°. With `63` = 3 the counts at each lift-off and landing were about 62 instead of 37, consistent with tracking from higher up; the height itself was not measured. The settings last until the sensor restarts.

## From the PC

```sh
a970 ask 3 4 0x07 0x08 0x09 0x0a   # surface quality, sum, maximum and minimum of the pixels
a970 ask 5 0x63 3                  # lift distance high
a970 ask 5 0x42 0x80               # angle snap on
```

| Opcode | Request after `PLY` and the opcode | Reply |
| --- | --- | --- |
| `03` | A count at byte 4, then 1 to 8 register addresses | The request, then one byte per address. Only reading registers are allowed: IDs, image statistics and the settings above. |
| `05` | Register at byte 4, value at byte 5: `63` with 2 or 3, or `42` with 0 or `80` | The request, then the value read back at byte 6 |

## In your firmware

[board.h](../firmware/board.h) declares `sensor_read(reg)`, `sensor_write(reg, value)`, `sensor_motion()` and `sensor_report`. Call them from the main loop only, never from an interrupt. `micros()` gives timestamps from SysTick.
