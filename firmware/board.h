#pragma once
#include <stdint.h>
#include <stdbool.h>

#define REG(addr) (*(volatile uint32_t *)(uintptr_t)(addr))
#define CK(off) REG(0x40088000u + (off))
#define BIT(n) (1u << (n))
#define AP_BASE 0x2a00u
#define USB(off) REG(0x400a8000u + (off))

typedef struct {
    int16_t x, y;
    int8_t wheel, pan;
    uint8_t buttons;
} Sample;

// Raw switch bit positions in switches() and MI_02 diagnostics.
enum {
    SW_LEFT,
    SW_RIGHT,
    SW_MIDDLE,
    SW_FORWARD,
    SW_BACK,
    SW_DPI,
    SW_DPI_DOWN,
    SW_LIGHTING,
};

// Positions mapped by hand on the test unit. The logo shares a rear pixel.
enum { DPI_PIXEL = 0, REAR_FIRST_PIXEL = 1, LOGO_PIXEL = 6, REAR_LAST_PIXEL = 11, PIXELS = 12 };
typedef struct {
    uint8_t r, g, b;
} RGB;

extern volatile uint32_t ticks;
_Noreturn void return_to_loader(void);
void delay_us(uint32_t us);
void inputs_init(void);
uint8_t switches(void);
uint8_t encoder(void);

// wheel.c: interrupt-timed encoder edges, decoded into detent steps.
void wheel_init(void);
void wheel_irq(void);
int8_t wheel_poll(void); // detent steps since the last call

bool sensor_init(void);
void sensor_sleep(void);
uint8_t sensor_read(uint8_t reg);
void sensor_write(uint8_t reg, uint8_t value);
bool sensor_motion(Sample *sample);
// The rest of the last 12-byte motion burst. motion bit 7: new motion. Pixel values are 0-127, shutter is 16 bits.
typedef struct {
    uint8_t motion, observation, squal, sum, max, min;
    uint16_t shutter;
} SensorReport;
extern SensorReport sensor_report;
void set_cpi(uint8_t code);
extern uint8_t sensor_id, srom_id, cpi;

enum { AIM_FRAME_SIDE = 36, AIM_FRAME_BYTES = AIM_FRAME_SIDE * AIM_FRAME_SIDE };
bool sensor_start(const uint8_t program[4094]);
void sensor_spi_fast(bool fast); // 2 MHz instead of 1 MHz; sensor_init returns to 1 MHz
void sensor_burst(uint8_t reg, uint8_t *out, unsigned count, unsigned first_us, unsigned gap_us);
void sensor_burst_begin(uint8_t reg, unsigned first_us);
void sensor_burst_read(uint8_t *out, unsigned count, unsigned gap_us);
void sensor_burst_end(void);
uint32_t micros(void); // ticks * 1000 plus the SysTick phase, wraps after 71 minutes
extern volatile uint32_t heartbeat; // main loop stamp, checked by SysTick

void lights_init(void);
void lights_irq(void);
void lights_pause(void);
void lights_resume(void);
void lights_render(uint32_t ms, bool asleep);
extern volatile uint32_t led_scans;
RGB rainbow(unsigned phase); // 0..1535, wraps

void usb_start(void);
void usb_poll(void);
bool usb_report(const Sample *sample);
bool usb_aux(const uint8_t *report, unsigned count);
bool usb_awake(void);
bool usb_suspended(void);
bool usb_fine_wheel(void); // the PC enabled the HID resolution multiplier: 120 units per detent

// MI_02 GET_INPUT, little-endian. GET_FEATURE defaults to the first 8 bytes.
typedef struct {
    uint8_t tag, product, srom, cpi, switches, encoder, motions, tick16;
    uint32_t ms, tx_done, changes, bursts;
    int32_t x, y, wheel;
    uint32_t samples;
    uint32_t scans, rgb, indicator;
    uint8_t api, profile, stage, interval, effect, brightness, speed, flags;
    uint16_t dpi, aux;
} Diagnostics;
_Static_assert(sizeof(Diagnostics) == 64, "diagnostic layout");
extern Diagnostics diag;
