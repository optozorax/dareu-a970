// The firmware compiled for the PC, for tests that drive it from outside: link tests/play.c,
// firmware/defaults.c and a layout's C files, and include this. The Makefile does it with the minimal
// layout; a layout kept elsewhere can test itself the same way, see docs/development.md.
#pragma once
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

// Once, first: the mouse starts and runs six ticks with a press, some motion and one notch.
void sim_start(void);

// ---- The PC side of the vendor interface ----

// GET_REPORT: the 64-byte status, or its first 8 bytes, which also answer sim_feature().
void sim_get(uint8_t *out, int length);
void sim_feature(const uint8_t data[8]);
// Any 64-byte packet. True if the firmware answered.
bool sim_exchange(const uint8_t out[64], uint8_t in[64]);
// "PLY", the opcode and some bytes. True if it was answered; packets streamed meanwhile are skipped.
bool sim_ask(uint8_t opcode, const void *data, unsigned size, uint8_t reply[64]);
#define SIM_ASK(reply, opcode, ...) \
    sim_ask(opcode, (const uint8_t[]){0, __VA_ARGS__} + 1, sizeof((const uint8_t[]){0, __VA_ARGS__}) - 1, reply)
// The next packet that the mouse sends by itself.
bool sim_poll_in(uint8_t in[64]);
uint16_t sim_u16(const uint8_t *p);
uint32_t sim_u32(const uint8_t *p);

// ---- Buttons, wheel and keys, one main-loop tick at a time ----

// Switches as the board reads them.
enum { LEFT = 1, RIGHT = 2, MIDDLE = 4, FORWARD = 8, BACK = 16, DPI = 32, UNDER = 128 };
// What the mouse sent since sim_clear(). seen has bit N set if the button byte N was sent: after a
// plain left click it is 1 << 0 | 1 << 1.
typedef struct {
    uint32_t seen;
    uint8_t last;
    int wheel;
    struct {
        uint8_t length, data[16];
    } keys[512];
    unsigned count;
} Sent;
extern Sent sent_by_mouse;
void sim_clear(void);
// busy: the PC does not take the last key report.
void sim_tick_with(uint8_t held, int8_t notches, bool busy);
void sim_hold(uint8_t held, unsigned count);
void sim_press(uint8_t held, uint8_t button);
void sim_roll(uint8_t held, int notches);
// The keys tapped since sim_clear(), in order, with everything released at the end.
#define KEY_TAP(mods, key) ((uint32_t)(mods) << 8 | (key))
#define MEDIA_TAP(usage) (0x10000u | (usage))
unsigned sim_taps(uint32_t *out, unsigned room);
void sim_check_taps(int line, const uint32_t *expected, unsigned count);
#define CHECK_TAPS(...) \
    sim_check_taps(__LINE__, (const uint32_t[]){0, __VA_ARGS__} + 1, sizeof((const uint32_t[]){0, __VA_ARGS__}) / 4 - 1)

void sim_layers_reset(void); // the PC went to sleep or reset the mouse
bool sim_keys_busy(void);
int sim_smooth(int notches);

// ---- Sensor and lights ----

int sim_motion(int x, int y); // one tick with this motion; returns what is left of x
int sim_tick(void);
// Through the layout's on_motion(): the report's fields.
void sim_sample(uint8_t raw, int x, int y, int wheel, int out[5]); // x, y, wheel, pan, buttons
void sim_frame(uint8_t out[39]); // 12 pixels and the indicator, after ten ticks
unsigned sim_sensor_inits(void);
unsigned sim_last_write(void);
bool sim_spi_fast(void);
void sim_set_cpi(uint8_t code);

// ---- The wheel's contacts ----

void sim_wheel_pins(uint8_t pins);
void sim_wheel_sample(uint32_t us);
int sim_wheel_tick(int *steps); // ten contact samples; returns the fine units
int sim_wheel_replay(const uint32_t *us, const uint8_t *pins, int count, uint32_t *when, int8_t *step, int room);
int sim_multiplier(int value);
bool sim_fine_wheel(void);
void sim_bus_reset(void);

// ---- Settings in flash ----

int sim_restart_settings(void); // power-up; returns the CPI code that the layout asks for
void sim_break_settings(void);
void sim_erase_settings(void);
