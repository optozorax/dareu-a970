// A970 V108, scan tables from initialized SRAM 0x754, 0x778, 0x78c and 0x7a8.
// Four active-high rows on PB2..5. Three RGB triplets per row. The other
// three possible rows stay inactive, as in the original timer handler.
#include "app.h"

#define PA(off) REG(0x400b0000u + (off))
#define PB(off) REG(0x400b2000u + (off))
#define PC(off) REG(0x400b4000u + (off))
#define BFTM(off) REG(0x40076000u + (off))
#define GPTM(off) REG(0x4006e000u + (off))
#define ROWS 0x003cu
#define COL_B 0x1dc0u
#define COL_C 0x000eu
#define LED_IRQ BIT(17)
#define SET 36
#define CLEAR 40

// One aligned store per plane so the timer can never see a torn port mask.
static volatile uint32_t planes[4][6];
volatile uint32_t led_scans;
static uint8_t row, plane;
static bool running;

static void blank(void) {
    PC(CLEAR) = COL_C;
    PB(CLEAR) = COL_B | ROWS;
}

static void arm(unsigned us) {
    BFTM(8) = 0;
    BFTM(12) = 48 * us - 1;
    BFTM(0) = 7; // interrupt, one-shot, enable
}

void lights_irq(void) {
    BFTM(4) = 0;
    if (!running)
        return;
    PB(CLEAR) = COL_B;
    PC(CLEAR) = COL_C;
    if (plane == 0) {
        PB(CLEAR) = ROWS;
        row = (row + 1) & 3;
        PB(SET) = BIT(row + 2);
        ++led_scans;
    }
    uint32_t pins = planes[row][plane];
    PC(SET) = pins >> 16;
    PB(SET) = pins & COL_B;
    // Six bit planes. Maximum slot is comparable to V108's 629 us.
    arm(20u << plane);
    if (++plane == 6)
        plane = 0;
}

void lights_pause(void) {
    REG(0xe000e180) = LED_IRQ;
    running = false;
    BFTM(0) = 0;
    blank();
    GPTM(0x90) = GPTM(0x94) = GPTM(0x98) = 0;
    REG(0xe000e280) = LED_IRQ;
}

void lights_resume(void) {
    row = 3;
    plane = 0;
    BFTM(4) = 0;
    running = true;
    REG(0xe000e100) = LED_IRQ;
    arm(20);
}

void lights_init(void) {
    // Same timer clock enables as V108, CKCU APBCCR1.
    CK(0x30) |= 0x30300;
    lights_pause();
    PA(CLEAR) = BIT(3);
    PB(CLEAR) = BIT(15);
    PC(CLEAR) = BIT(0);
    // PB10..12 select GPIO. Leave the debug and input pins untouched.
    REG(0x4002202c) = (REG(0x4002202c) & ~0x000fff00u) | 0x00011100u;
    PB(0) |= COL_B | ROWS | BIT(15);
    PC(0) |= COL_C | BIT(0);
    PA(0) |= 15;
    // V108's stage-color PWM on PA0..2. No visible LED identified on this unit.
    GPTM(0x10) = 0;
    GPTM(0x84) = 0;
    GPTM(0x88) = 65535;
    GPTM(0x40) = GPTM(0x44) = GPTM(0x48) = 6;
    GPTM(0x54) = 0x15;
    GPTM(0x50) = 0x15;
    GPTM(0x10) = 1;
    REG(0x40022020) = (REG(0x40022020) & ~0xfffu) | 0x444;
    led_scans = 0;
}

static RGB hue(unsigned phase) {
    phase %= 1536;
    uint8_t v = phase;
    uint8_t w = 255 - v;
    switch (phase >> 8) {
    case 0:
        return (RGB){255, v, 0};
    case 1:
        return (RGB){w, 255, 0};
    case 2:
        return (RGB){0, 255, v};
    case 3:
        return (RGB){0, w, 255};
    case 4:
        return (RGB){v, 0, 255};
    default:
        return (RGB){255, 0, w};
    }
}


void lights_render(uint32_t ms, bool asleep) {
    static uint32_t last;
    if (asleep) {
        if (running)
            lights_pause();
        return;
    }
    if (running && ms - last < 10)
        return;
    last = ms;
    RGB pixels[PIXELS] = {0}, c = {0};
    draw(pixels, &c, ms);
    GPTM(0x90) = (uint32_t)c.r << 8;
    GPTM(0x94) = (uint32_t)c.g << 8;
    GPTM(0x98) = (uint32_t)c.b << 8;
    diag.indicator = (uint32_t)c.r << 16 | (uint32_t)c.g << 8 | c.b;
    for (unsigned r = 0; r < 4; r++) {
        RGB a = pixels[3 * r], b = pixels[3 * r + 1], d = pixels[3 * r + 2];
        if (!r)
            diag.rgb = (uint32_t)a.r << 16 | (uint32_t)a.g << 8 | a.b;
        for (unsigned k = 0; k < 6; k++) {
            unsigned bit = 4u << k;
            planes[r][k] =
                (a.r & bit ? BIT(17) : 0) | (a.g & bit ? BIT(18) : 0) | (a.b & bit ? BIT(19) : 0) |
                (b.r & bit ? BIT(6) : 0) | (b.g & bit ? BIT(7) : 0) | (b.b & bit ? BIT(8) : 0) |
                (d.r & bit ? BIT(10) : 0) | (d.g & bit ? BIT(11) : 0) | (d.b & bit ? BIT(12) : 0);
        }
    }
    if (!running)
        lights_resume();
}

RGB rainbow(unsigned phase) {
    return hue(phase);
}
