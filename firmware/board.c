#include "board.h"

#define GPIO(port, off) REG(0x400b0000u + (port) * 0x2000u + (off))
#define AFIO(port, high) REG(0x40022020u + (port) * 8u + (high) * 4u)
#define SPI(off) REG(0x40004000u + (off))
enum { A, B, C };
uint8_t sensor_id, srom_id, cpi;
extern const uint8_t sensor_program[4094];

void delay_us(uint32_t us) {
    // 48 MHz core, deliberately conservative for SPI inter-command gaps.
    uint32_t n = 16 * us + 1;
    __asm volatile(".syntax unified\n 1: subs %0, #1\n bne 1b" : "+l"(n)::"cc");
}

static void pullups(unsigned port, uint32_t mask) {
    GPIO(port, 0) &= ~mask;
    GPIO(port, 4) |= mask;
    GPIO(port, 12) &= ~mask;
    GPIO(port, 8) |= mask;
}

void inputs_init(void) {
    // Select GPIO only for the pins we use, preserving the debug pins.
    AFIO(B, 1) = (AFIO(B, 1) & ~(15u << 20)) | (1u << 20);
    pullups(A, BIT(14) | BIT(15) | BIT(8) | BIT(10) | BIT(11));
    pullups(B, BIT(0) | BIT(1) | BIT(13));
    pullups(C, BIT(4) | BIT(5));
}

uint8_t switches(void) {
    unsigned a = ~GPIO(A, 28), b = ~GPIO(B, 28);
    return ((a >> 14) & 3) | ((b & 3) << 2) | ((a >> 4) & 16) | ((a >> 5) & 96) | ((b >> 6) & 128);
}

uint8_t encoder(void) {
    return (GPIO(C, 28) >> 4) & 3;
}

static uint8_t transfer(uint8_t out) {
    unsigned timeout = 10000;
    while (!(SPI(20) & 1))
        if (!--timeout)
            return_to_loader();
    SPI(16) = out;
    while (!(SPI(20) & 4))
        if (!--timeout)
            return_to_loader();
    return SPI(16);
}
static void select_sensor(void) {
    SPI(0) |= BIT(4);
}
static void deselect(void) {
    SPI(0) &= ~BIT(4);
}

static void put(uint8_t reg, uint8_t value) {
    select_sensor();
    transfer(reg | 0x80);
    transfer(value);
    delay_us(62);
    deselect();
    delay_us(150);
}
static uint8_t get(uint8_t reg) {
    select_sensor();
    transfer(reg);
    delay_us(140);
    uint8_t value = transfer(0);
    deselect();
    delay_us(17);
    return value;
}

void set_cpi(uint8_t code) {
    put(0x0f, code); // 50 * (code + 1) counts per inch
    cpi = get(0x0f);
}

void sensor_sleep(void) {
    // V108 0x42de, powered down while USB is suspended.
    put(0x3b, 0xb6);
}

static bool start_sensor(const uint8_t *program) {
    GPIO(A, 36) = BIT(7);
    GPIO(A, 0) |= BIT(4) | BIT(5) | BIT(7);
    GPIO(A, 4) |= BIT(6);
    AFIO(A, 0) = (AFIO(A, 0) & 0xffffu) | 0x55550000; // PA4..7 SPI0
    SPI(0) = 0;
    SPI(4) = 0x4508; // master, format 5, 8 bits
    SPI(24) = 0;
    SPI(12) = 23; // 48 MHz / (2 * 24)
    SPI(0) = 9;
    select_sensor();
    delay_us(100);
    deselect();
    delay_us(200);
    put(0x3a, 0x5a);
    delay_us(50000);
    put(0x3d, 0x95);
    delay_us(1000);
    put(0x3d, 0x15);
    for (unsigned i = 2; i <= 6; ++i)
        get(i);
    sensor_id = get(0);
    if (sensor_id != 0x40)
        return false;

    if (program) {
        put(0x10, 0);
        put(0x13, 0x1d);
        delay_us(10000);
        put(0x13, 0x18);
        select_sensor();
        transfer(0xe2);
        delay_us(100);
        for (unsigned i = 0; i < sizeof sensor_program; ++i)
            transfer(program[i]);
        deselect();
        delay_us(200);
    }
    srom_id = get(0x2a);
    if (program && srom_id != 0x0a)
        return false;
    put(0x10, 2);
    set_cpi(15);
    return true;
}

bool sensor_init(void) {
    return start_sensor(sensor_program);
}

// Reset the sensor and upload another 4,094-byte program in place of the stock one.
// A rejected upload leaves srom_id with the value read back and returns false.
bool sensor_start(const uint8_t program[4094]) {
    return start_sensor(program);
}

void sensor_spi_fast(bool fast) {
    uint32_t cr0 = SPI(0);
    SPI(0) = cr0 & ~1u; // change the divider with the block disabled
    SPI(12) = fast ? 11 : 23; // 48 MHz / (2 * (divider + 1))
    SPI(0) = cr0;
}

// Multi-byte read with select held. first_us follows the address byte, gap_us each data byte.
// The three parts can be spread over several main loop ticks. No other SPI access may happen
// between sensor_burst_begin() and sensor_burst_end().
void sensor_burst_begin(uint8_t reg, unsigned first_us) {
    select_sensor();
    transfer(reg & 0x7f);
    delay_us(first_us);
}

void sensor_burst_read(uint8_t *out, unsigned count, unsigned gap_us) {
    for (unsigned i = 0; i < count; ++i) {
        out[i] = transfer(0);
        if (gap_us)
            delay_us(gap_us);
    }
}

void sensor_burst_end(void) {
    deselect();
    delay_us(20);
}

void sensor_burst(uint8_t reg, uint8_t *out, unsigned count, unsigned first_us, unsigned gap_us) {
    sensor_burst_begin(reg, first_us);
    sensor_burst_read(out, count, gap_us);
    sensor_burst_end();
}

SensorReport sensor_report;

bool sensor_motion(Sample *s) {
    put(0x50, 0xff);
    select_sensor();
    transfer(0x50);
    delay_us(35);
    uint8_t motion = transfer(0xff);
    delay_us(4);
    uint8_t observation = transfer(0xff);
    delay_us(4);
    uint8_t xl = transfer(0xff), xh = transfer(0xff);
    uint8_t yl = transfer(0xff), yh = transfer(0xff);
    // The burst continues with SQUAL, raw sum, maximum, minimum and the shutter.
    uint8_t squal = transfer(0xff), sum = transfer(0xff), max = transfer(0xff), min = transfer(0xff);
    uint8_t sh = transfer(0xff), sl = transfer(0xff);
    deselect();
    if (motion != 0xff)
        sensor_report = (SensorReport){motion, observation, squal, sum, max, min, sh << 8 | sl};
    if (!(motion & 0x80) || motion == 0xff)
        return false;
    // Follow V108 axis signs. Confirm orientation with a physical movement test.
    s->x = -(int16_t)(xl | (xh << 8));
    s->y = -(int16_t)(yl | (yh << 8));
    return true;
}

// Public register access for experiments from the main loop.
uint8_t sensor_read(uint8_t reg) {
    return get(reg & 0x7f);
}
void sensor_write(uint8_t reg, uint8_t value) {
    put(reg, value);
}
