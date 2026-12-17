# Open firmware for the wired DAREU A970

Firmware for the wired DAREU A970 gaming mouse, USB ID `260D:1059`, written from scratch in C. It goes on the mouse over USB through the mouse's own loader, the one DAREU's updater uses: nothing has to be opened or soldered, and the original firmware goes back the same way.

<img src="docs/images/a970-parts.jpg" alt="The A970 from above with its parts named: left, right, wheel, forward, back and DPI buttons, the rear lights and the logo" width="560">

What the buttons, the wheel and the lights do is a [layout](layouts/README.md), in the spirit of QMK keymaps:

- [`default`](docs/default.md) behaves like the original firmware: profiles, DPI stages, light effects, button bindings and macros, and it answers the settings commands of DAREU's program.
- [`minimal`](layouts/minimal/layout.c) is a plain mouse in 20 lines.
- Your own: a few C functions, in this repository or your own. The core can also scroll smoothly and filter the contacts of a worn wheel. [One that does](https://github.com/optozorax/mouse_layout), with layers on the side buttons and a program for Windows, is the author's.

```mermaid
flowchart LR
    SEN["Optical sensor"] -- movement --> CORE
    SW["Buttons and wheel"] -- contacts --> CORE
    FL["a970, the flasher"] == "new firmware" ==> LD
    subgraph MCU["The mouse's chip"]
        LD["USB loader,<br/>always stays"] -- starts --> CORE
        CORE["<b>Core</b><br/>knows the hardware"]
        CORE <--> LAY["<b>Layout</b><br/>default, minimal<br/>or your own"]
    end
    CORE == "movement, buttons,<br/>scrolling, keys" ==> PC["The PC"]
    CORE -- colors --> LED["12 RGB lights"]
    LAY <-- settings --> DP["DAREU's program<br/>or your own"]
```

## Status

Hardware interfaces and compatible behavior were investigated with a retail mouse and DAREU's public update package.

| Part | State |
| --- | --- |
| The core: tracking, seven buttons, wheel, lights, USB, settings in flash | In daily use on the author's mouse, with the author's own layout |
| `default` | Runs on the mouse. Tried with DAREU's own program: DPI, polling rate, X/Y sensitivity, light effects and colors, bindings and recorded macros work. The mouse saves them by itself; that part is new and has only run in the offline tests. Not supported: DAREU's double click, auto run and fire mode bindings, and the sensor height setting. [Details](docs/default.md#with-dareus-program) |
| `minimal` | Installed on the mouse with `a970`, which checked it first (layout, sensor, silent at rest); Windows sees its own usage page and name |
| `a970`, the flasher | On Windows, `info`, `dump`, `install` (check build first, over our firmware and over the original) and `restore` (with saved settings written back) work on the mouse. Since then `install` saves the original's settings earlier; over the original that has only run in the simulator. The Linux build has not run on a mouse yet. |
| Going back to the original | With `a970 restore`, and with DAREU's own updater, which works from `default` too |

## Is it your mouse?

Only the **wired** A970 with USB ID `260D:1059`. On Windows: Device Manager, the mouse, Properties, Details, Hardware Ids shows `VID_260D&PID_1059`. On Linux: `lsusb` shows `260d:1059`. Other DAREU mice are other hardware: do not use this on them. DAREU's update package also holds `3336.exe`, for another mouse (`260D:1041`): never run it on this one.

## Install

You need `a970` for your system (`a970.exe` or `a970-linux`), and `default.bin` with `default-check.bin` next to it. `make release` builds them all, see [Build](#build).

1. Get the way back first: DAREU's update package for the A970, `DAREU_A970_Mouse_20221031.zip`, from DAREU's downloads. `a970 restore DAREU_A970_Mouse_20221031.zip` without `--write` only checks it: it must say `Files checked`, since `a970` accepts only that exact file.
2. Close DAREU's program and other mouse tools. Plug the mouse in directly, and keep another mouse or the keyboard at hand.
3. `a970 info` names the firmware that runs now, `V108` for the original.
4. `a970 install default.bin --write`

```mermaid
flowchart LR
    A["Check the files:<br/>whole, and a pair"] --> B["Start the check build,<br/>25 seconds at most"]
    B --> C["Save the original's<br/>settings to a file"]
    C --> D["Check that it answers,<br/>its sensor works and<br/>it is silent at rest"]
    D --> E["<b>Install the firmware<br/>for good</b>"]
    A -. "no" .-> X["The mouse was<br/>not touched"]
    C -. "cannot" .-> Y["Nothing else goes on.<br/>The mouse waits<br/>in its loader"]
    D -. "fails" .-> Y
    D -. "fails, with --fallback" .-> Z["The fallback goes on"]
```

`install` first runs `default-check.bin` for 25 seconds. That build must answer, its sensor must work and it must stay quiet at rest; then it returns to the loader by itself, and only then does `default.bin` go on for good. A build that fails these checks never goes on; a fault they cannot see still can, and then [the table below](#if-something-goes-wrong) helps. Leave the cable in until `a970` says `Installed`.

The original keeps its settings in flash that our firmware does not use. `install` also saves them to `a970-original-settings.bin`, with a checksum, before anything can destroy them; if that fails, nothing else goes on (`--force` goes on without them). Keep that file.

On Linux, copy [flasher/70-a970.rules](flasher/70-a970.rules) to `/etc/udev/rules.d/` and replug the mouse, or run `a970` as root. Windows needs no driver.

## Back to the original

`a970` takes the original firmware out of DAREU's `DAREU_A970_Mouse_20221031.zip` (see [Install](#install)), or out of the installer inside it, or out of its updater `3337.exe`. Then:

```sh
a970 restore DAREU_A970_Mouse_20221031.zip --write
```

`restore` first looks for the original's settings in flash. If they are gone, give it the saved ones with `--settings a970-original-settings.bin`, or erase them with `--clear-settings` so that the original starts without settings (not yet tried on a mouse). [flasher/README.md](flasher/README.md) has the details.

## If something goes wrong

```mermaid
flowchart LR
    P["Power"] --> L{"A complete<br/>firmware in<br/>flash?"}
    L -- yes --> K{"Left and right<br/>held down?"}
    K -- no --> R["<b>The firmware runs</b><br/>USB 260D:1059"]
    L -- no --> W["<b>The loader waits</b><br/>USB 04D9:A246"]
    K -- yes --> W
    R -- "stuck for 2 seconds,<br/>or a970 asks" --> W
    W -- "a970 install<br/>or restore" --> R
```

| What the PC sees | What to do |
| --- | --- |
| The mouse, `260D:1059` | Any firmware, ours or the original: `a970 install` and `a970 restore` work. |
| A loader, `04D9:A246` | The mouse waits in its loader, after a failed check for example. `a970 info` shows its USB port; `a970 install` or `a970 restore` with `--port PORT` program it. Other devices use the same loader ID, so `a970` touches a waiting loader only on the port you name. |
| Neither | Check the cable and the port. If the mouse never shows up again, it needs Holtek's factory recovery, which has not been tried on this board: [board guide](docs/board.md#factory-recovery). |

The loader lives in the lowest 7 KB of flash, and nothing here writes there. At power-on it starts the installed firmware, so a firmware that crashes before its USB starts would leave only the factory recovery: that is what the check build is for. Our installed builds also return to the loader by themselves when their main loop stalls for 2 seconds, and when both main buttons are held while the mouse is plugged in: that check comes before the sensor, the lights and USB start.

## Build

```sh
make              # build/play-dev.bin and its check build build/play.bin, layout default
make LAYOUT=minimal
make test         # the core, the layouts and the flasher, offline, in simulators
make a970         # build/a970, or build/a970.exe from WSL, where Windows has the mouse
make release      # build/release: a970 for Linux (and Windows from WSL), default and minimal
```

The firmware needs `arm-none-eabi-gcc` and GNU Make; the tests also need a C compiler for the PC and gzip; `a970` needs Rust. Put a build on the mouse with `a970 install build/play-dev.bin --check build/play.bin --write`.

## Documentation

| Topic | Where |
| --- | --- |
| Installing, restoring, the flasher as a library | [flasher/README.md](flasher/README.md) |
| Layouts: what they can do, and how to write your own | [layouts/README.md](layouts/README.md) |
| The default layout, close to the original firmware | [docs/default.md](docs/default.md) |
| The board: chip, pins, USB interfaces, boot, recovery | [docs/board.md](docs/board.md) |
| The update format, the flash map and how flashing works | [docs/loader.md](docs/loader.md) |
| The optical sensor: its interface, as the firmware uses it | [docs/sensor.md](docs/sensor.md) |
| The wheel: encoder, filter for worn contacts, smooth scrolling | [docs/wheel.md](docs/wheel.md) |
| Working on the firmware: check builds, asking the mouse, testing a layout of your own | [docs/development.md](docs/development.md) |

## The mouse at a glance

| Part | Details |
| --- | --- |
| MCU | Holtek HT32F52341, Arm Cortex-M0+ at 48 MHz, 64 KiB flash, 8 KiB RAM. USB loader in low flash, application from `0x2A00`. [Board guide](docs/board.md) |
| USB | Full speed, reports every 1 ms. Interfaces: mouse, keyboard/consumer, vendor and loader entry. The loader enumerates as `04D9:A246`. |
| Optical sensor | DAREU "AIM" on SPI, with a program uploaded at every start. [Sensor guide](docs/sensor.md) |
| Buttons | Left, right, middle, forward, back, DPI and the lighting switch underneath |
| Wheel | Two contacts, sampled at 10 kHz. [Wheel guide](docs/wheel.md) |
| Lights | 12 RGB pixels: the DPI button, and eleven around the rear, one of them behind the logo |

## Repository layout

| Folder | Contents |
| --- | --- |
| `firmware/` | The core in C: startup, board, USB, sensor, wheel, lights, settings |
| `layouts/` | `default` and `minimal`, each a folder with its C files and `rules.mk` |
| `flasher/` | `a970` in Rust: the program, and a library for other programs |
| `docs/` | How everything works |
| `tests/` | Offline tests in C, against simulated registers |
| `vendor/` | The sensor's program from the original firmware, [not ours](vendor/README.md) |
| `descriptors/` | USB report descriptors captured from the original firmware, which the tests compare with ours |

DAREU's updater and installer are not part of this repository.

## License

MIT, see [LICENSE](LICENSE), except `vendor/`. DAREU and Holtek names identify the hardware. This project is not affiliated with them.
