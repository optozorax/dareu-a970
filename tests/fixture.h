// Run the real sample loop and HID packet routines against simulated input.
// Host RAM stands in for USB registers. Event flags are driven explicitly.
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "../firmware/board.h"

static uint32_t mmio[0xc0000 / 4], core[0x300 / 4];
static uint32_t *reg_addr(uint32_t a) {
    if (a >= 0xe000e000) {
        assert(a < 0xe000e300);
        return &core[(a - 0xe000e000) / 4];
    }
    assert(a >= 0x40000000 && a < 0x400c0000);
    return &mmio[(a - 0x40000000) / 4];
}
#undef REG
#define REG(addr) (*reg_addr(addr))
#define HOST_TEST
#include "../firmware/core.c"
// The layout is compiled on its own, as on the mouse, so that its names cannot meet the core's.
// Flash and option bytes for opcode 24: each byte tells its own address.
const uint8_t *test_memory(uint32_t address) {
    static uint8_t byte;
    assert(address < 0x10000 || (address >= 0x1ff00000 && address < 0x1ff00030));
    byte = (address ^ address >> 8 ^ address >> 24) & 0xff;
    return &byte;
}
#include "../firmware/led.c"
#include "../firmware/wheel.c"
#include "../firmware/usb.c"

#define TRIAL_MS 15000
static void tick_once(void);
#define usb_poll tick_once
#include "../firmware/main.c"
#undef usb_poll

volatile uint32_t ticks, heartbeat;
uint8_t sensor_id = 0x40, srom_id = 10, cpi = 15;
static unsigned grab_reads, sensor_inits, last_write = 0x100;
static unsigned burst_reg, burst_pos;
static bool burst_held, spi_fast; // no other SPI access may happen while a burst holds select
static uint32_t fake_us; // added to the tick time by the wheel tests
uint32_t micros(void) {
    return ticks * 1000u + fake_us;
}
static jmp_buf done;

_Noreturn void return_to_loader(void) {
    abort();
}
void inputs_init(void) {
}
void delay_us(uint32_t us) {
    (void)us;
}
void sensor_sleep(void) {
}
bool sensor_init(void) {
    assert(!burst_held);
    spi_fast = false; // the real sensor_init returns SPI to 1 MHz
    ++sensor_inits;
    srom_id = 10;
    return true;
}
void set_cpi(uint8_t code) {
    assert(!burst_held);
    cpi = code;
}
static uint8_t active_lift = 2, active_snap;
uint8_t sensor_read(uint8_t reg) {
    assert(!burst_held);
    switch (reg) {
    case 0x02:
        return 0x90; // motion and first raw pixel ready
    case 0x29: // every third read has no valid pixel yet
        ++grab_reads;
        return grab_reads % 3 == 0 ? 0 : 0x80 | (grab_reads & 0x7f);
    case 0:
        return sensor_id;
    case 0x0f:
        return cpi;
    case 0x2a:
        return srom_id;
    case 0x42:
        return active_snap;
    case 0x63:
        return active_lift;
    default:
        return reg;
    }
}
void sensor_write(uint8_t reg, uint8_t value) {
    assert(!burst_held);
    last_write = reg << 8 | value;
    if (reg == 0x42)
        active_snap = value;
    else if (reg == 0x63)
        active_lift = value;
    else if (reg == 0x29)
        grab_reads = 0;
    else if (reg != 0x10 && reg != 0x12 && reg != 0x24 && reg != 0x02 && reg != 0x50)
        abort();
}
void sensor_burst_begin(uint8_t reg, unsigned first_us) {
    (void)first_us;
    assert(!burst_held);
    burst_held = true;
    burst_reg = reg;
    burst_pos = 0;
}
void sensor_burst_read(uint8_t *out, unsigned count, unsigned gap_us) {
    (void)gap_us;
    assert(burst_held);
    for (unsigned i = 0; i < count; ++i, ++burst_pos)
        out[i] = (burst_reg + burst_pos) & 0x7f;
}
void sensor_burst_end(void) {
    assert(burst_held);
    burst_held = false;
}
void sensor_burst(uint8_t reg, uint8_t *out, unsigned count, unsigned first_us, unsigned gap_us) {
    sensor_burst_begin(reg, first_us);
    sensor_burst_read(out, count, gap_us);
    sensor_burst_end();
}
void sensor_spi_fast(bool fast) {
    spi_fast = fast;
}
bool sensor_start(const uint8_t program[4094]) {
    ++sensor_inits;
    srom_id = program[0];
    return program[0] == 10;
}
SensorReport sensor_report = {0, 0x7f, 90, 60, 120, 20, 0x0147};
bool sensor_motion(Sample *s) {
    if (ticks != 1 && ticks != 2)
        return false;
    s->x = 201;
    s->y = -151;
    return true;
}
uint8_t switches(void) {
    // One noisy sample, then a stable press.
    return ticks == 1 || ticks == 3 || ticks == 4 ? 0x01 : 0;
}
static int fake_pins = -1; // set by the wheel tests
uint8_t encoder(void) {
    if (fake_pins >= 0) // a pin driven low by the self-test reads low
        return fake_pins & ~(REG(0x400b4000) >> 4) & 3;
    const uint8_t pins[] = {0, 0, 0, 0, 1, 3, 3};
    return pins[ticks];
}
