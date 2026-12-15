# Scroll wheel

[wheel.c](../firmware/wheel.c) reads the encoder, filters contact noise, turns contact changes into notches and, in our firmware, spreads each notch over time.

## Encoder

The wheel closes two contacts to ground, on PC4 and PC5, with the MCU's pull-ups. Rolling away from the hand goes 00 → 01 → 11 → 10 → 00, and the wheel rests at 00 and 11. One notch changes both contacts, so there is one position between two notches and no finer signal. The pins are also ADC channels 10 and 11. Read that way, open contacts sit at the supply voltage and closed ones between 0 and 20 percent of it, which fits metal contacts with changing resistance. The stock V108 routine at `0x6e5c` polls the same pins as plain inputs.

## Filter

The author's wheel is worn. Its contacts flicker for milliseconds around each change, up to thousands of times per second, while spending most of that time in the right state. Three rules deal with it:

- **Hold.** A timer samples both contacts every 100 µs. Each contact has an up/down counter and changes state only after 2 ms of net time in the new state.
- **Same way.** When both contacts change together within 100 ms of the last notch, the wheel is assumed to keep its direction.
- **No instant reversal.** A notch against the direction of one less than 40 ms earlier is dropped. If the next one goes the same way, the first notch was the noise: both count, and it is taken back.

Nine minutes of the author's scrolling, 157,672 contact changes, replayed through each decoder:

| Decoder | Notches | Wrong-way steps |
| --- | ---: | ---: |
| Every change trusted, PlayDev `7ab0` | 2,713 | 225 |
| Two equal samples 1 ms apart, as V108 does | 2,102 | 1 |
| 2 ms hold, plain decoding | 2,201 | 0 |
| All three rules | about 2,237 | 0 |

A wrong-way step is a single step against both its neighbors within 250 ms. The notch count stays within 2,201–2,205 for holds from 0.5 to 3 ms and falls above 4 ms, so 2 ms leaves room on both sides. [wheel.c](../tests/wheel.c) in the tests replays [the recording](../tests/data/worn-wheel.gz) through the firmware code. The log of `7ab0` lost some entries during heavy noise, so treat the counts as close estimates.

## Fine steps over USB

The mouse interface adds a Resolution Multiplier to the stock report, following Microsoft's [Enhanced Wheel Support in Windows](https://download.microsoft.com/download/b/d/1/bd1f7ef4-7d72-419e-bc5c-9f79ad7bb66e/wheel.docx). Windows writes 1 to the feature report when it starts the mouse, and the wheel byte then counts 1/120 of a notch. A PC that never writes it keeps getting whole notches. The seven report bytes keep their positions.

## Scroll feel

Below a chosen speed every notch scrolls its plain distance. Above it the distance per notch follows a curve up to the full boost. The speed is averaged over two gaps, because the two contacts close unevenly, and the first notch of a roll never gets a boost.

| Setting | Default | Effect |
| --- | ---: | --- |
| `start` | 45 | Notches per second where the boost begins. |
| `full` | 90 | Notches per second where it is complete, with a smooth rise in between. |
| `boost` | 35 | Extra distance at full boost, in tenths. 35 makes a notch count 4.5 times. |
| `inertia` | 0 | In tens of ms. The boosted part runs out this slowly after the wheel stops. 0 adds it at once. Calm scrolling has none. |
| `tau` | 30 | Smoothness: the time constant in ms of each of two low-pass stages. 0 sends a notch at once. |
| `period` | 4 | Milliseconds between wheel reports. |

The defaults come from the author's recording: relaxed rolls at 10–35 notches per second, flicks at 60–110. An earlier version boosted every gap under 60 ms, which was 85 percent of them.

Inertia ends on a click, on turning back, or after four calm notches in a row. A flick never ended with more than two slow notches in the recording, so its natural slowdown does not cut it off.

A layout can switch all of this off with `wheel_plain(true)`, so that each notch is one plain report, as games expect.

Opcode 18 changes these settings until the mouse restarts. A layout that keeps them saves `wheel_tune` (in [app.h](../firmware/app.h)) with `settings_save()` and hands it back with `wheel_set()` at start; the core does not save them by itself.

## Packets

Opcode 18 (`PLY 0x12`) takes an action in byte 4. Every reply carries the state from byte 12: multiplier, then `tau`, `boost`, `start`, `full`, `inertia` and `period`, then the filtered pins shifted left by two with the raw pins below. Notches, units sent and the device time in µs follow from byte 20 as 32-bit values, and lost changes in byte 32.

| Action | Request |
| --- | --- |
| 0 | State only |
| 1 | Stream contact changes for byte 5 seconds, 0 to stop |
| 2 | Set `tau`, `boost`, `start`, `full`, `inertia`, `period` from bytes 5–10 |
| 3 | Byte 5 test notches, signed, one every byte 6 ms |
| 5 | Self-test: pull the MCU's own pins low through byte 5 full cycles, signed, one change every byte 6 ms. Byte 7 adds flicker. Refused unless both contacts are open. One cycle is two notches. |
| 6 | Hold the switches in byte 5 down for byte 6 ms, for tests |

Changes arrive as `PLY 0x93` packets: count, lost log entries, lost changes, current pins, then up to fourteen 32-bit words with the time in µs shifted left by four, the filtered pins in bits 2–3 and the raw pins in bits 0–1.

## Wear

The mouse counts every change of the raw contacts and every change that passed the filter, since power-up. A clean encoder changes twice per notch, so more raw changes than filtered ones are flicker. The core keeps both in `wheel_flips` and `wheel_changes`, for a layout that reports them.

## Build options

`WHEEL_LOG_ENABLE`, `WHEEL_FILTER_ENABLE` and `WHEEL_SMOOTH_ENABLE` in a layout's [rules.mk](../layouts/README.md#rulesmk) add the contact log and self-tests, the filter, and the smoothing with boost and inertia. Without the filter every contact change counts; without smoothing each notch is 120 units at once.
