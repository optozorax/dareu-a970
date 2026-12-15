# Working on the firmware

To install a finished build, [a970](../flasher/README.md) is enough. This page is for changing the core or a layout and trying it often.

## Build and test

```sh
make                      # build/play-dev.bin and its 25-second check build build/play.bin, layout default
make LAYOUT=minimal
make LAYOUT_DIR=../my-layout   # a layout kept in its own folder or repository
make test                 # the core, both layouts and the flasher, offline
```

`FILL=0xe800` pads the check build up to that address, so that the loader writes and compares the highest pages too. It also writes over the original firmware's settings at `0xb800`, so leave it out on a mouse that may go back to the original.

## On the mouse

```sh
a970 install build/play-dev.bin --check build/play.bin --write
```

The check build runs first. `a970` asks it for its layout, checks that the sensor answers and that the mouse sends nothing at rest, and ends it; then the persistent build goes on. A build that fails the check never goes on; faults the check cannot see still can. If the mouse is left in its loader, `a970 info` shows the port and `--port PORT` reaches it. Use the mouse alone on a direct port, close other mouse programs, and keep another input device at hand.

The persistent build has no time limit, but a main loop that stalls for 2 seconds returns to the loader by itself. Holding both main buttons while plugging the mouse in does the same. That check comes before the sensor, the lights and USB start, so it also rescues a build that hangs in them. A normal replug afterwards starts the installed firmware again.

## Asking the mouse

`a970 ask` sends one request to our running firmware and prints the 64 bytes that it answers. The first number is the `PLY` opcode, the rest are the bytes after it, decimal or `0x` hex. The [board guide](board.md#host-commands) lists the opcodes.

```sh
a970 ask 26                    # the layout's name and features
a970 ask 3 2 0x00 0x2a         # two sensor registers: its product ID and program ID
a970 ask 5 0x63 3              # a sensor setting, here the higher lift distance, until it restarts
a970 ask 18 0                  # the wheel's state
a970 dump flash.bin            # all 64 KiB of flash, reading only
```

## Without the mouse

`make test` compiles the firmware for the PC over simulated registers and runs the programs in [tests/](../tests/). A layout in another folder can test itself the same way: [play.h](../tests/play.h) has functions that press buttons, roll the wheel, send requests and read back reports, keys and lights. Link [play.c](../tests/play.c), `firmware/defaults.c` and the layout's own C files with a program of yours that uses them:

```sh
cc -std=gnu11 -Wall -Wredundant-decls -I../DAREU/firmware -I../DAREU/tests \
   test.c my-layout/*.c ../DAREU/tests/play.c ../DAREU/firmware/defaults.c -o test
```

```c
#include "play.h"

int main(void) {
    sim_start();
    sim_clear();
    sim_press(0, LEFT);
    assert(sent_by_mouse.seen == (1 << 0 | 1 << 1)); // nothing, then button 1
    sim_clear();
    sim_roll(0, 3);
    assert(sent_by_mouse.wheel == 3);
}
```
