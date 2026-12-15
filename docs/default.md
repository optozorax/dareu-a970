# The default layout

The [default layout](../layouts/default/) does what the original DAREU firmware does: six profiles, each with eight DPI stages, the original's light effects, a binding for every input, and macros. It answers the original's settings commands, so DAREU's own program configures it, and it adds the filter for worn wheel contacts.

```sh
make LAYOUT=default         # build/play-dev.bin, and build/play.bin with a 25-second limit
a970 install build/play-dev.bin --check build/play.bin --write
```

Differences from the original that a user can notice: none known. Three that a program can: the mouse's report descriptor has Windows' fine wheel, which Windows uses to the same effect, DPI stages above 12,000 are scaled in the firmware, and its USB device version is 2.10 where the original's is 1.08. The names are the original's: `USB Gaming Mouse` by `HOLTEK`. Requests that it does not understand are kept: `PLY` opcode `0x40` returns the last 16, so that a run of DAREU's program shows what is still missing. Each entry is 9 bytes: the kind (1 feature report, 2 packet, 3 binding entry: its slot and 4 bytes, 4 macro: 5, the slot and the number of parts), then the request.

## With DAREU's program

Tried on the mouse with DAREU's `A970 Mouse.exe`: DPI stages, polling rate, separate X and Y sensitivity, the light effects and colors, bindings such as volume up and down, and recorded macros in all three modes work. The program sends everything as 8-byte feature reports on MI_02, the button table and colors as 64-byte packets after the feature report that announces them.

- **Macros.** The program keeps one macro per button. Command 5 (`05 00 SLOT PARTS`) announces it, then PARTS packets of 64 bytes follow: a repeat count (two bytes, high first), then one pair per event, a byte with bit 7 for a release and the delay before the event in milliseconds (`7f`: the next two bytes hold it), and the key's USB usage or a mouse button (`f0`-`f4`); two zero bytes end it. The layout turns the events into its timed steps: each holds what is down, the newest key with the modifiers or the newest mouse button. The steps of all macros share the profile's 72; a new macro replaces the button's old steps and the rest move together. One that does not fit is refused, and the button keeps its old one.
- **Macro bindings** are type `0a`: the slot, then the mode plus one: 1 runs the macro as often as its repeat count says, 2 loops until any button is pressed (that press does nothing else), 3 loops while the button is held. A macro is only taken for a button that the table made a macro.
- **Saving.** The program has no save command, so the layout saves by itself: three seconds after the last change, as soon as the mouse rests for a moment, the profile goes to flash, and the mouse starts with it next time. Unplugging it earlier loses the change. What the mouse's own buttons change, the DPI stage or the light effect, lasts until it loses power, so that everyday clicks do not wear the flash out; a save takes the state of that moment.
- **Entries without an equivalent**, such as DAREU's auto run and fire mode (`0f`) or double click (`0c 01`), leave that button's binding as it was; the rest of the table is taken, and the entry goes to the log.
- **Not yet:** the sensor height (command 4, low or high; the sensor's lift setting), auto run, fire mode and double click.

## What a profile holds

Settings change in RAM at once; saving writes a profile to flash. Changes from DAREU's program are saved by themselves, see above; those from [API 2](#its-own-settings-requests-api-2) when it asks. Power-up selects the most recently saved valid profile. The profiles live in the layout's eight flash pages at `0xea00`; an upgrade keeps them.

- **DPI stages.** Eight, each from 50 to 18,000 CPI in steps of 50, with its own indicator color. Up to 12,000 the sensor takes the value directly. Higher values use a lower sensor setting and scale the motion in the firmware, keeping the remainder: at 18,000 the sensor runs at 9,000 and motion doubles. A mask says which stages the DPI button cycles through; option bits reverse scrolling, X or Y.
- **Pointer.** 125, 250, 500 or 1,000 Hz, X and Y from 0 to 200 percent, debounce from 1 to 30 samples, and a scroll multiplier from 1 to 10. The rate limits how often the mouse queues reports; USB keeps its 1 ms interval.
- **Lighting.** Static, breath, neon, cycle, rainbow, chase, stage, off, or direct, where each of the twelve pixels has its own color; brightness from 0 to 50, speed from 1 to 10, and a direction for the moving effects. Eight palette colors. The LEDs take six bits per channel, so the lowest two bits of a scaled value make no difference. The stage indicator shows the active stage's color. The lighting button underneath cycles the original's effects on release and turns the lights off and on after a three-second hold.
- **Bindings and timed steps,** below.

## Buttons

| Input index | Signal | Default action |
| --- | --- | --- |
| 0, 1, 2 | PA14, PA15, PB0 | Left, right, middle |
| 3, 4 | PB1, PA8 | Mouse buttons 5, 4 per this mouse's V108 table |
| 5, 6 | PA10, PA11 | DPI cycle, DPI down |
| 7 | PB13 | Lighting |
| 8, 9 | Wheel up, down | Scroll +1, −1 |
| 10 | First three switches together | Unassigned |
| 11–15 | Inputs 0–4 while a shift binding is held | Unassigned |

Each input takes one action, with up to three parameters. Binding an input to `SHIFT` selects the second layer, inputs 11–15, while it is held. The wheel and the chord work best with one-shot actions. Keep usable main buttons on each layer.

| Action in [default.h](../layouts/default/default.h) | Parameters |
| --- | --- |
| `MOUSE` | Button 1–5 |
| `KEY` | Keyboard usage, a modifier bitmask, a second usage; both optional |
| `MEDIA` | Consumer usage, up to 0x2ff |
| `SYSTEM` | System control bitmask 0–7. These can put the PC to sleep or power it down. |
| `SCROLL`, `PAN` | Signed steps, −127 to 127 |
| `DPI_NEXT`, `DPI_UP`, `DPI_DOWN`, `RATE_NEXT` | None |
| `DPI_SET`, `DPI_HOLD` | Stage. Hold selects it while the button is down. |
| `LIGHT_NEXT`, `LIGHT_TOGGLE`, `BRIGHTER`, `DIMMER` | None |
| `PROFILE_SET`, `PROFILE_NEXT` | Profile for set |
| `REPEAT_CLICK` | Mouse button and a full period from 8 to 255 ms |
| `MACRO` | First step and the repeat count; zero repeats while the button is held |
| `DISABLED`, `SHIFT` | None |

**Timed steps.** Each profile has 72 step slots, shared by all its macros. A step holds one output state, what is down, for 1 to 255 ms; a step of zero ms ends the sequence, and a step with nothing down is a release or a pause. A step shorter than the report interval is stretched until it is delivered. DAREU's program writes recorded macros as such steps, see above.

## Its own settings requests (API 2)

Besides the original's commands, the layout takes eight-byte feature reports on MI_02 of its own: `a9 opcode index data[5]`, plus the zero report ID that Windows puts in front. Set bit 7 of the opcode to read. Unused bytes are zero. A reply echoes the first three bytes and carries the value; a refusal is `a9 ff opcode`. The original `CPI1` command still works. Check the 64-byte GET_INPUT status first: tag `0x50` and API 2 at byte 52 mean this layout runs.

| Opcode, decimal | Index | Data bytes |
| --- | --- | --- |
| 1 | Profile on write | Returns active slot in byte zero |
| 2 | 0 | Effect, palette index, brightness, speed, reverse |
| 3 | Stage | CPI u16 little-endian, red, green, blue |
| 4 | 0 | Report interval in ms, X percent, Y percent, debounce, wheel multiplier |
| 5 | Input | Action ID and three parameters |
| 6 | Step | Action ID, two parameters and duration in ms |
| 7, 8 | Color or pixel | Red, green, blue |
| 9 | 1 save, 2 reload, 3 RAM reset | ASCII A970 then active slot. Write only. |
| 10 | 0 | Selected stage, enabled mask, option bits |

The numbers of the actions and effects are the order of their names in [default.h](../layouts/default/default.h). [tests/default.c](../tests/default.c) drives the real C handlers with these requests and with the original's. The translation of the original's commands lives in [original.c](../layouts/default/original.c). Other layouts answer none of this.
