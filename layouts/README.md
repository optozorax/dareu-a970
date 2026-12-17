# Layouts

A layout says what the buttons, the wheel and the lights do. It is a folder with C files and a `rules.mk`. Build one and put it on the mouse with

```sh
make LAYOUT=minimal
a970 install build/play-dev.bin --check build/play.bin --write
```

`build/play.bin` is the same layout with a 25-second limit: [a970](../flasher/README.md) runs and checks it first, and only then installs `build/play-dev.bin`. Without `LAYOUT`, `make` builds `default`.

A layout of your own can live anywhere, in your own repository for example: `make LAYOUT_DIR=/path/to/folder` builds it, named after its folder unless `LAYOUT` names it. Its own tests can run on the PC the way `make test` runs these, see [Without the mouse](../docs/development.md#without-the-mouse).

The idea is QMK's: the core in `firmware/` knows the hardware, and a layout overrides the few functions it needs, as a QMK keymap overrides `process_record_user()`. There are no keymap arrays or layout languages: a mouse has seven buttons, and plain C says it best.

| Layout | What it is |
| --- | --- |
| [minimal](minimal/layout.c) | A plain mouse, 20 lines: five buttons, the wheel, the DPI button switches between 800 and 1600 |
| [default](default/) | Like the original firmware: profiles, DPI stages, effects, bindings, macros and the original's settings commands. [Its guide](../docs/default.md) |

## Functions a layout may define

All are in [mouse.h](../firmware/mouse.h). [defaults.c](../firmware/defaults.c) supplies the ones a layout leaves out, and those make a plain mouse. Every millisecond runs through them in this order, the layout's functions in blue:

```mermaid
flowchart LR
    S["Sensor, contacts<br/>and wheel are read"] --> A("on_sample()")
    A --> B("on_tick()")
    B --> C["Contacts are<br/>debounced"]
    C --> D("on_press()")
    D --> E("on_button()")
    E --> F("on_motion()")
    F --> G["Smooth scrolling,<br/>one key report"]
    G --> H["Report to the PC,<br/>if anything changed"]
    classDef hook fill:#2f81f7,stroke:#1f6feb,color:#ffffff
    class A,B,D,E,F hook
```

| Function | When |
| --- | --- |
| `layout_init()` | Once at start, after the settings are loaded |
| `on_button(button, pressed)` | A switch went down or up. Return true to keep a press from the PC. |
| `on_motion(sample)` | Every millisecond, with movement, wheel notches and mouse buttons to change |
| `on_tick(ms)` | Every millisecond, before the buttons |
| `draw_lights(pixels, indicator, ms)` | About 100 times a second |
| `on_packet(data)` | Every 64-byte packet from the PC, before the core. Return true to take it. |
| `on_feature(request, reply)` | Every 8-byte feature report from the PC, before the core |
| `on_suspend(sleeping)` | The PC went to sleep or reset the mouse, or woke up |
| `on_sample(raw, ms)` | Every millisecond, before the buttons, with the sensor's motion and the wheel as they came. To watch the mouse, for statistics for example. |
| `on_press(switches)` | Switches that went down this tick, before `on_button()`. Return true to take them: they then do nothing at all until released. |
| `on_stream(data)` | The vendor interface has room and nothing else waits: fill a packet and return true to send it |
| `layout_parts()` | Bits the layout adds to the identity reply's feature byte |

Each layout keeps its own state: layers, modes, anything. The core does not know about layers.

## Helpers

| Helper | What it does |
| --- | --- |
| `tap_key(mods, key)`, `tap_media(usage)` | Keyboard shortcuts and media keys, queued, one at a time |
| `send_keyboard(report, length)` | A whole keyboard, system or media report, for keys held as long as a button |
| `send_packet(data)` | A 64-byte packet to the PC |
| `debounce_set(samples)`, `report_interval(ms)` | How many equal samples change a switch, and how often the mouse reports |
| `layout_page(n)`, `layout_page_write(n, words, count)` | Eight flash pages of 512 bytes for the layout alone |
| `cancel_held(switches)` | Releases held mouse buttons at the PC now |
| `switches_held()` | Which switches are down |
| `cpi_set(code)` | CPI as (code + 1) × 50. It comes back by itself after every sensor restart. |
| `wheel_stop()`, `wheel_plain(on)` | Drop smooth scrolling on its way; one plain report per notch, for games |
| `settings_save()`, `settings_load()`, `settings_state()` | Up to 32 bytes of the layout's settings in flash, kept with the scroll settings |
| `rainbow(phase)` | A color from the circle |

## rules.mk

| Switch | What it adds | Flash | RAM |
| --- | --- | --- | --- |
| `WHEEL_FILTER_ENABLE` | The filter for worn wheel contacts | 0.1 KB | — |
| `WHEEL_SMOOTH_ENABLE` | Smooth scrolling with boost and inertia, through Windows' fine wheel | 0.8 KB | — |
| `WHEEL_LOG_ENABLE` | The wheel's [contact log and self-tests](../docs/wheel.md#packets) | 1.2 KB | 0.4 KB |

Sizes are measured on `minimal`, which is 13 KB with 0.8 KB of RAM without any. There is room for 48 KB of program and 8 KB of RAM.

Two more lines:

- `PRODUCT = Name` is the name the PC shows for the mouse, up to 31 letters; without it, the layout's name. `MANUFACTURER = Name` adds a maker's name, which the mouse otherwise does not give.
- `ORIGINAL_REPORTS = yes` gives the keyboard and vendor interfaces the original firmware's reports, byte for byte, so that DAREU's program finds the mouse and sends its settings. Only `default` wants that. Without it the vendor interface has usage page `FF4D` of its own, and programs made for the original leave the mouse alone: DAREU's program reports no mouse. [descriptors.h](../firmware/descriptors.h) has both.

## USB commands

The layout sees every packet first. The core answers `PLY` opcodes 0–3, 5, 18, 24, 26 and `0x7f`, see the [board guide](../docs/board.md#host-commands); 26 tells the layout's name and features. New layouts should use `0x40`–`0x7e`; `default` uses `0x40`.

## Tests

`make test` runs the core with every feature and the minimal layout, and the default layout with its own tests, in a simulator, offline. On the mouse, `a970 install build/play-dev.bin --check build/play.bin --write` runs the check build first. A layout kept elsewhere can test itself the same way, see [Without the mouse](../docs/development.md#without-the-mouse).
