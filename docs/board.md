# Programming the A970 board

Start with [main.c](../firmware/main.c) to change how input becomes a mouse report. All firmware here is for the HT32F52341 board that enumerated as 260D:1059. The MCU runs the code in this directory. A separate optical processor needs the SROM data embedded by [srom.S](../firmware/srom.S).

## Boot contract

[Linker script](../firmware/a970.ld) places the vector table at 0x2a00, limits code and initialized data in flash to 0xc000 bytes (ends before 0xea00, where the layout's flash pages begin) and uses RAM from 0x20000008. The [HT32F52341](https://www.keil.arm.com/devices/holtek-ht32f52341/features/) has a Cortex-M0+ and 8 KiB RAM. The initial stack is 0x20001ff8. The loader reads a flag at 0x20000000 across a system reset. Keep that word reserved.

[start.c](../firmware/start.c) disables old interrupts, moves VTOR, initializes RAM, switches from the internal oscillator to a 48 MHz PLL, resets USB and starts a 1 ms SysTick. USB and SPI are polled. The check build's SysTick handler calls `return_to_loader()` after 25,000 ticks even if the USB loop makes no progress. Our builds also stamp a heartbeat on every pass of the main loop. If it is more than 2 s old, SysTick enters the loader. On this mouse a deliberate hang reached the loader 2.7 s later, so a persistent image with a stuck command can still be reflashed over USB. Holding both main buttons while plugging the mouse in also enters the loader, before the sensor, the lights and USB start; the check build skips this check. Fault vectors and bounded clock and SPI waits use the same routine. There is no guarantee of recovery if the image cannot execute these paths. If the mouse is left waiting in the loader, `a970 info` shows its USB port and `a970 install` or `a970 restore` with `--port PORT` program it; [a970](../flasher/README.md) touches a loader on no other port.

To request IAP, disable interrupts, store `0x55aafaf5` at `0x20000000`, issue DSB, write `0x05fa0004` to AIRCR at `0xe000ed0c` and issue DSB again. The USB command and timeout were both exercised. The persistent build also checks for bits 0 and 1 held together about 10 ms into board initialization.

## Pins

[board.c](../firmware/board.c) contains the register operations. Pin functions can be cross-checked against the [HT32F52341 datasheet, pin assignment and alternate functions](https://www.holtek.com.tw/webapi/11842/HT32F52231_241_331_341_Datasheet_v220.pdf#page=28). Register names and bit positions were checked against the HT32F52331_41 SVD in [Holtek's device pack](https://www.keil.arm.com/packs/ht32_dfp-holtek/versions/). The author confirmed the switch names, visible lights, tracking and wheel direction by hand.

| MCU pins | Current interpretation |
| --- | --- |
| PA14, PA15 | Active low bits 0 and 1, left and right |
| PB0, PB1, PA8 | Active low bits 2, 3 and 4, middle, forward and back |
| PA10, PA11, PB13 | Active low bits 5, 6 and 7. PA10 is the DPI switch. PA11 is unobserved and assigned DPI down in the stock profile. PB13 is the underside lighting switch. |
| PB2–5 | Four active LED matrix rows |
| PC1–3, PB6–8, PB10–12 | Three RGB column groups |
| PA0–2 | GPTM channels 0–2 for the auxiliary PWM output, with no visible LED identified |
| PA3, PB15, PC0 | Inactive matrix rows held low |
| PA9, PA12, PA13 | BOOT, SWCLK, SWDIO. Access on the PCB is unverified. |
| PB9, PB14 | Functions on this board are unknown. |
| USBDP, USBDM | Dedicated data pins for USB full speed |
| PC4, PC5 | Two-bit wheel encoder state, PC4 is the low bit |
| PA4, PA5, PA6, PA7 | SPI0 clock, MOSI, MISO, select, all AF5 |

GPIO inputs use pull-ups. The main loop samples once per new tick. Two identical samples set the five USB button bits. A timer samples the wheel 10,000 times a second and filters contact noise, so the loop can wait for the sensor. [How the wheel works](wheel.md) A layout assigns them in `on_button()`, see [layouts](../layouts/README.md). Keep the raw mask available for diagnosis.

### Visible LED layout

<img src="images/a970-parts.jpg" alt="The A970 from above with its parts named: left, right, wheel, forward, back and DPI buttons, the rear lights and the logo" width="480">

Matrix pixel 0 lights the DPI button. Pixels 1–11 run clockwise around the rear strip, from 3 to 9 o’clock. Pixel 6 also lights the DAREU logo. Set these together for a whole-strip effect or separately for animation. Our firmware uses pixel 0 for the current CPI color and keeps the rear animation independent. The optional thirteenth RGB value in direct frames drives PA0–PA2.

### SPI0 transactions

SPI0 base is 0x40004000. CR0 is 9, CR1 is 0x4508, and the divider is 23 for a nominal 1 MHz. Toggle CR0 bit 4 for select. Transfer MSB first in eight-bit words. The delays below are the nominal values in this build. `delay_us()` measured about 1.7 times longer, for example 17.0 ms for 10 ms, so the real gaps are larger still. `micros()` gives SysTick time for measurements.

- To write, select, send `reg | 0x80` then the byte, wait 62 µs, deselect and wait 150 µs.
- To read, select, send the register, wait 140 µs, clock one byte out with zero, deselect and wait 17 µs.
- For reset write `3a ← 5a`, wait 50 ms, write `3d ← 95`, wait 1 ms, write `3d ← 15` and read 02 through 06. Check product register 00 for `40`.
- For SROM loading write `10 ← 00`, `13 ← 1d`, wait 10 ms and write `13 ← 18`. With select held, send `e2`, wait 100 µs and clock out all 4,094 program bytes. Deselect, wait 200 µs and read SROM ID register 2a. This unit returned `0a`. Write `10 ← 02`, then set resolution in 0f and read it back.
- For a motion burst write `50 ← ff`, then select, send `50`, wait 35 µs and read twelve bytes: motion flags, observation, X low, X high, Y low, Y high, then surface quality, sum, maximum and minimum of the pixels, shutter high and low. The first two byte gaps are 4 µs. Accept motion bit 7 unless the first byte is ff. Interpret both deltas as signed little-endian 16-bit values. The current code negates both axes to follow the original orientation.

The assumed resolution is `50 × (code + 1)` counts per inch. 0f is the 800 setting and 17 is 1200. Only the register change has been measured. The default is reapplied on boot. Failed sensor identification leaves USB diagnostics and switch input available.

The core also answers reads of sensor registers and two sensor settings, lift and angle snap. Bit 1 of the status flags lets a layout pause the motion bursts while it uses the sensor itself; CPI changes, register reads and tuning are refused meanwhile. [Sensor guide](sensor.md)

## USB device

[usb.c](../firmware/usb.c) polls the full-speed peripheral. Endpoint zero serves descriptors and HID class requests. Endpoint registers start at 0x400a8014 with stride 20 and the packet SRAM is at 0x400aa000. For a reference on the toggle semantics see [HT32 USB endpoint handling](https://docs.rs/crate/ht32-usbd/0.1.1/source/src/endpoint.rs).

| Interface | Interrupt endpoints | Implementation |
| --- | --- | --- |
| MI_00 | 81 IN | Mouse. Seven-byte HID report or three-byte boot mouse. |
| MI_01 | 82 IN | Keyboard, system and consumer reports, from the layout. The original also had a vendor report on page FF02, which only `ORIGINAL_REPORTS` keeps. |
| MI_02 | 85 IN, 06 OUT | Bidirectional 64-byte packets plus diagnostic and feature transfers on EP0. Usage page FF4D, or the original's FF01 with `ORIGINAL_REPORTS`. |
| MI_03 | 83 IN, 04 OUT | Loader synchronization and CRC-checked request to restart in IAP. The original's report, page FF00, in every build. |

MI_00 sends seven bytes: the five button bits, X and Y (signed, 16 bits, little-endian), the wheel and the horizontal pan (signed bytes). In our firmware the wheel counts 1/120 of a notch once the PC sets the [resolution multiplier](wheel.md#fine-steps-over-usb). Boot mode sends buttons 1–3 plus two signed 8-bit deltas. Pending motion accumulates until the IN endpoint becomes available. A mouse at rest sends nothing: Windows takes every report as a person at the mouse and would not switch the screen off or go to sleep.

### Status

Use MI_02 HID GET_REPORT, type input, ID 0, for a 64-byte snapshot. GET_REPORT, type feature, ID 0, reads just the first eight bytes. The firmware uses no numbered report IDs; Windows wants an extra zero byte in front of every report.

| Offset | Type | Meaning |
| --- | --- | --- |
| 0–3 | 4 × u8 | Tag `50`, the sensor's product ID and program ID, CPI code |
| 4–7 | 4 × u8 | Raw pressed mask, encoder AB, low byte of the motion count, low byte of the uptime divided by 16 |
| 8 | u32 | Uptime in ms |
| 12 | u32 | Reports that the PC has taken from MI_00 |
| 16 | u32 | OR of all observed switch changes since startup |
| 20 | u32 | Bursts reporting motion |
| 24, 28, 32 | 3 × i32 | Cumulative X, Y and wheel, wrapping at 32 bits |
| 36 | u32 | Number of samples taken |
| 40, 44, 48 | 3 × u32 | Frames that the LED matrix has shown, color of pixel 0, color of the indicator output |
| 52–58 | 7 × u8 | API (1, or 2 with `default`), then `default`'s profile, stage, report interval, effect, brightness and speed |
| 59 | u8 | Flags. Bit 0: the sensor works. Bit 1: a layout uses it for something else. |
| 60, 62 | 2 × u16 | CPI, and the reports sent on MI_01 |

The fields are [Diagnostics](../firmware/board.h). Keep the packet 64 bytes.

DAREU's program looks for the usage pages FF01 and FF02, so it sees only `default`, which answers its settings commands; with the other layouts it reports no mouse. MI_03 accepts the common [programming entry sequence](loader.md) in every build. All the reports are in [descriptors.h](../firmware/descriptors.h); `make test` checks them against the ones captured from the original in [descriptors/](../descriptors).

### Host commands

MI_02's interrupt endpoints take 64-byte packets: `PLY`, an opcode and 60 bytes. The answer repeats the four header bytes. `a970 ask` sends them, see [Working on the firmware](development.md#asking-the-mouse).

| Opcode | Request, offsets in the packet | Answer |
| --- | --- | --- |
| 0 | Anything | The same: an echo |
| 1 | 13 colors of 3 bytes from 4: the twelve pixels, then the indicator | The PC has the lights now |
| 2 | | The layout has its lights back |
| 3, 5 | Sensor registers and settings | [Sensor guide](sensor.md#from-the-pc) |
| 18 | The wheel | [Wheel guide](wheel.md#packets) |
| 24 | Address u32 at 4, length up to 48 at 8 | Byte 9: 0, or 1 if refused. The memory from 16: flash, or the 48 option bytes at `1ff00000` |
| 26 | | Features at 8, the layout's name from 9, where the image ends at 40; in a check build the `cksum` and length of its firmware at 44 and 48 |
| 127 | Only in check builds | None: the main loop stops, and the mouse returns to its loader |

An 8-byte feature report `PCPI`, the CPI code and three zeros sets the CPI until the layout changes it: 1200 is `50 43 50 49 17 00 00 00`. A layout adds its own requests through `on_packet()` and `on_feature()`, see [layouts](../layouts/README.md#usb-commands). The core's are in [core.c](../firmware/core.c).

## Factory recovery

Holtek documents a factory ISP loader for the HT32F52341. The built-in loader uses the chip's USB data pins or UART1 on PA4/PA5. The chip selects factory ISP when the PA9_BOOT pin is low at reset. The mouse's working IAP path uses its separate loader in main flash. DAREU's updater and `a970` use that loader. [Holtek AN0628, boot mode and interface tables](https://www.holtek.com/webapi/116745/AN0628EN.pdf) · [HT32F52341 pin table](https://www.holtek.com.tw/webapi/11842/HT32F52231_241_331_341_Datasheet_v220.pdf#page=30) · [HT32F52341 flash layout](https://www.manualzz.com/doc/71743185/holtek-ht32f52341-32-bit-arm-cortex-m0--mcu-user-manual)

On the A970 PCB, access to PA9_BOOT and the debug/reset pads has yet to be established. The PB13 switch in the stock firmware is evidence for a lighting control and provides no known PA9 connection. A board photo and continuity check can identify the BOOT pad. The first recovery test is to enter factory ISP from power-up and confirm chip identification and read access through Holtek's programmer. If readable, preserve the loader and settings sectors before attempting recovery. The V108 updater package contains the application image and version, so it cannot supply a full board backup by itself.
