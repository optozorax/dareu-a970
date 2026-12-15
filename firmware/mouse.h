// What a layout sees of the mouse. A layout is one folder in layouts/ with C files and a rules.mk;
// layouts/README.md explains them. It overrides some of the functions below, as a QMK keymap
// overrides process_record_user(), and calls the helpers. Everything runs in the main loop.
#pragma once
#include "board.h"

// ---- Functions a layout may define. firmware/defaults.c has the ones it leaves out. ----

// Once at start, after the settings are loaded. Load the layout's own settings here.
void layout_init(void);

// A switch went down or up: SW_LEFT and so on from board.h. Return true to keep a press from the
// PC. A press that went out goes up at the PC with its release, whatever is returned then.
// Left, right, wheel button, back and forward are mouse buttons 1 to 5; the others never reach
// the PC by themselves.
bool on_button(uint8_t button, bool pressed);

// Each millisecond, after the buttons: movement, wheel notches in s->wheel and the mouse buttons the
// core lets through in s->buttons (bit 0 is button 1). Change them freely.
void on_motion(Sample *s);

// Each millisecond, before the buttons.
void on_tick(uint32_t ms);

// About 100 times a second. Pixel 0 is the DPI button, 1 to 11 run along the back. *indicator is
// a separate color output, PA0 to PA2, with no visible LED on the test unit. The PC can take the
// lights over for a while; then this is not called.
void draw_lights(RGB pixels[PIXELS], RGB *indicator, uint32_t ms);

// Every 64-byte packet from the PC on the vendor interface comes here first. Return true if the
// layout takes it, false to leave it to the core, which answers "PLY" + its own opcodes. Answer with
// send_packet(). Layouts should use "PLY" opcodes 0x40 to 0x7e.
bool on_packet(uint8_t data[64]);

// An 8-byte feature report from the PC comes here first. Return true if the layout answers it in
// reply[], which starts as zeros; false leaves it to the core.
bool on_feature(const uint8_t request[8], uint8_t reply[8]);

// true: the PC went to sleep or reset the mouse. Held switches stay silent until released, and
// on_button() does not hear their release, so forget what you know about them. false: awake again.
void on_suspend(bool sleeping);

// Each millisecond, before the buttons, with the sensor's motion and the wheel notches as they came.
// For code that watches the mouse, statistics for example. Read only.
void on_sample(const Sample *raw, uint32_t ms);

// Switches that went down this tick, before on_button(). Return true to take them: they then do
// nothing at all, on_button() included, until they are released. To end something with any press.
bool on_press(uint8_t switches);

// The vendor interface has room for a packet and nothing else waits: fill data and return true to
// send it. For streams to a PC program.
bool on_stream(uint8_t data[64]);

// Bits the layout adds to byte 8 of the identity reply (opcode 26). The core uses 4, 16 and 32.
uint8_t layout_parts(void);

// ---- Helpers ----

// From board.h: ticks, the milliseconds since start.
// Debounced, one bit per SW_ value, all at once: when two switches go down in the same tick, the
// first on_button() call sees both. Leaves out switches that stay silent after a reset.
uint8_t switches_held(void);

// Releases these held switches at the PC now. Their press does not come back; on_button() still
// hears their release.
void cancel_held(uint8_t switches);

// Keyboard and media keys go out through the mouse's keyboard interface, one tap at a time, each
// after the PC has taken the one before. Up to 16 wait.
enum { MOD_CTRL = 1, MOD_SHIFT = 2, MOD_ALT = 4, MOD_GUI = 8 };
void tap_key(uint8_t mods, uint8_t key); // USB HID usage, for example 0x17 for T
void tap_media(uint16_t usage);          // consumer usage, for example 0xe9 for volume up
bool keys_busy(void);                    // taps are still waiting
// A whole report on the keyboard interface, for keys held as long as a button: report 1 is
// modifiers and 14 keys (16 bytes with the ID), 2 is system control, 3 a 16-bit media usage.
// False if the PC has not taken the last one yet. Do not mix with taps.
bool send_keyboard(const uint8_t *report, unsigned length);

// One 64-byte packet to the PC on the vendor interface. False while the last one still waits.
bool send_packet(const uint8_t data[64]);

// Switches change after this many equal samples, one per millisecond: 1 to 30, 2 at start.
void debounce_set(uint8_t samples);
// Milliseconds between mouse reports, 1 at start.
void report_interval(uint8_t ms);

// CPI as code: (code + 1) * 50, so 31 is 1600. The core puts it back after every sensor restart.
void cpi_set(uint8_t code);
// From board.h: cpi, the code that the sensor has now.

// Scrolling.
void wheel_stop(void);            // drop smooth scrolling that is still on its way
void wheel_plain(bool plain);     // true: each notch is one plain report, for games

// Settings in flash, together with the scroll settings. Up to 32 bytes of the layout's own. Saving
// takes a few milliseconds; never do it on every tick.
enum { LAYOUT_SETTINGS = 32 };
bool settings_save(const void *data, unsigned size);
bool settings_load(void *data, unsigned size); // false if nothing of this size was saved
uint8_t settings_state(const void *data, unsigned size); // 0 nothing saved, 1 same, 2 changed since

// Eight flash pages of 512 bytes for the layout alone, at 0xea00-0xf9ff. Writing erases the page and
// writes the first word last, so a check word there marks a complete page.
enum { LAYOUT_PAGES = 8, LAYOUT_PAGE_BYTES = 512 };
const uint32_t *layout_page(unsigned page);
bool layout_page_write(unsigned page, const uint32_t *words, unsigned count);

// Lights.
// From board.h: RGB rainbow(unsigned phase), 0..1535, wraps.

// Little-endian numbers in packets.
void put16(uint8_t *p, uint32_t v);
void put32(uint8_t *p, uint32_t v);
