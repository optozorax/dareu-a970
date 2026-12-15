// The mouse without a layout. Buttons go to the layout and then to the PC, the CPI comes back
// after every sensor restart, keys are queued, settings are kept in flash, and the USB commands
// that every layout shares are answered here. Layouts change all this through mouse.h.
#include "app.h"
#include "storage.h"

static uint8_t held;      // debounced switches
static uint8_t debounce = 2, unsteady[8]; // samples so far that differ from held
static uint8_t passed;    // presses that went to the PC as mouse buttons
static uint8_t silent;    // held switches that stay silent until released
static uint8_t wanted = 31; // CPI code
static RGB frame[PIXELS + 1]; // from the PC; the last entry is the separate indicator
static bool direct;
static uint8_t lift_setting = 0xff, snap_setting = 0xff;

void put16(uint8_t *p, uint32_t v) {
    p[0] = v, p[1] = v >> 8;
}

void put32(uint8_t *p, uint32_t v) {
    put16(p, v), put16(p + 2, v >> 16);
}

// Flag bit 1: a layout uses the sensor itself. Leave it alone.
static bool sensor_free(void) {
    return (diag.flags & 3) == 1;
}

void cpi_set(uint8_t code) {
    if (code >= 240)
        return;
    wanted = code;
    if (!sensor_free())
        return; // controls_resume() sets it later
    if (cpi != code)
        set_cpi(code);
    diag.cpi = cpi; // sensor register readback
    diag.dpi = (cpi + 1) * 50;
}

static uint8_t write_sensor_option(uint8_t reg, uint8_t mask, uint8_t value) {
    sensor_write(reg, (sensor_read(reg) & ~mask) | value);
    return sensor_read(reg) & mask;
}

// After every sensor restart: the CPI and the options come back.
void controls_resume(bool ready) {
    diag.flags = ready;
    if (!ready)
        return;
    cpi_set(wanted);
    if (lift_setting != 0xff)
        write_sensor_option(0x63, 3, lift_setting);
    if (snap_setting != 0xff)
        write_sensor_option(0x42, 0x80, snap_setting);
}

// ---- Settings: the scroll settings and up to 32 bytes of the layout's, in one of two flash
// pages. The older copy stays until the new one is complete, so an interrupted save loses nothing.
enum { SETTINGS_MAGIC = 0x3153534d, SETTINGS_PAGE = 8, SETTINGS_WORDS = 13 }; // "MSS1" at 0xfa00
typedef union {
    uint32_t word[SETTINGS_WORDS];
    struct {
        uint32_t magic, sequence;
        WheelTune wheel;
        uint8_t size, spare;
        uint8_t layout[LAYOUT_SETTINGS];
        uint32_t check;
    };
} Settings;
_Static_assert(sizeof(Settings) == 4 * SETTINGS_WORDS, "settings layout");
_Static_assert(STORE_BASE + SETTINGS_PAGE * PAGE_BYTES == 0xfa00, "the settings stay at 0xfa00");
_Static_assert((unsigned)SETTINGS_PAGE == (unsigned)LAYOUT_PAGES, "the layout's pages come before the settings");

static uint32_t settings_check(const uint32_t *w) {
    uint32_t sum = 0x5a5aa5a5;
    for (unsigned i = 0; i < SETTINGS_WORDS - 1; ++i)
        sum = (sum << 5 | sum >> 27) ^ w[i];
    return sum;
}

// The newest valid copy, or null.
static const Settings *settings_find(void) {
    const Settings *best = 0;
    for (unsigned i = 0; i < 2; ++i) {
        const Settings *s = (const Settings *)(const void *)storage_page(SETTINGS_PAGE + i);
        if (s->magic == SETTINGS_MAGIC && s->check == settings_check(s->word) && s->size <= LAYOUT_SETTINGS &&
            (!best || s->sequence > best->sequence))
            best = s;
    }
    return best;
}

bool settings_save(const void *data, unsigned size) {
    if (size > LAYOUT_SETTINGS)
        return false;
    const Settings *old = settings_find();
    Settings s = {.word = {0}};
    s.magic = SETTINGS_MAGIC;
    s.sequence = old ? old->sequence + 1 : 1;
    s.wheel = wheel_tune;
    s.size = size;
    for (unsigned i = 0; i < size; ++i)
        s.layout[i] = ((const uint8_t *)data)[i];
    s.check = settings_check(s.word);
    unsigned page = SETTINGS_PAGE;
    if (old && (const void *)old == (const void *)storage_page(page))
        ++page;
    if (!storage_replace(page, s.word, SETTINGS_WORDS))
        return false;
    const Settings *now = settings_find();
    return now && now->sequence == s.sequence;
}

bool settings_load(void *data, unsigned size) {
    const Settings *s = settings_find();
    if (!s || s->size != size)
        return false;
    for (unsigned i = 0; i < size; ++i)
        ((uint8_t *)data)[i] = s->layout[i];
    return true;
}

uint8_t settings_state(const void *data, unsigned size) {
    const Settings *s = settings_find();
    if (!s)
        return 0;
    bool same = s->size == size;
    for (unsigned i = 0; same && i < size; ++i)
        same = s->layout[i] == ((const uint8_t *)data)[i];
    for (unsigned i = 0; i < sizeof wheel_tune; ++i)
        same &= ((const uint8_t *)&s->wheel)[i] == ((const uint8_t *)&wheel_tune)[i];
    return same ? 1 : 2;
}

void controls_init(bool ready) {
    const Settings *saved = settings_find();
    if (saved)
        wheel_set(&saved->wheel);
    diag.api = 1;
    diag.interval = 1; // minimum milliseconds between mouse reports
    layout_init();
    controls_resume(ready);
}


// ---- Keys. A tap takes up to three reports: modifiers, key, release. Each waits until the PC has
// taken the one before, so fast notches queue up instead of getting lost. ----
enum { TAPS = 16 };
static struct {
    bool media;
    uint8_t mods;
    uint16_t code;
} taps[TAPS];
static uint8_t tap_first, tap_count, phase;
static bool settled = true; // false: the PC may still see a key from before a reset

static void tap(bool media, uint8_t mods, uint16_t code) {
    if (tap_count < TAPS) {
        unsigned i = (tap_first + tap_count++) % TAPS;
        taps[i].media = media, taps[i].mods = mods, taps[i].code = code;
    }
}

void tap_key(uint8_t mods, uint8_t key) {
    tap(false, mods, key);
}

void tap_media(uint16_t usage) {
    tap(true, 0, usage);
}

bool send_keyboard(const uint8_t *report, unsigned length) {
    return usb_aux(report, length);
}

static bool send_keys(uint8_t mods, uint8_t code) {
    uint8_t report[16] = {1, mods, code};
    return usb_aux(report, sizeof report);
}

static bool send_media(uint16_t code) {
    uint8_t report[3] = {3, code & 0xff, code >> 8};
    return usb_aux(report, sizeof report);
}

bool keys_busy(void) {
    return tap_count || !settled;
}

void keys_tick(void) {
    if (!settled) { // release everything
        if (phase ? send_media(0) : send_keys(0, 0))
            settled = phase, phase = !phase;
        return;
    }
    if (!tap_count)
        return;
    bool media = taps[tap_first].media, last;
    uint8_t mods = taps[tap_first].mods;
    uint16_t code = taps[tap_first].code;
    if (media) {
        last = phase;
        if (!send_media(last ? 0 : code))
            return;
    } else {
        if (!phase && !mods)
            phase = 1;
        last = phase == 2;
        if (!send_keys(last ? 0 : mods, phase == 1 ? code : 0))
            return;
    }
    ++phase;
    if (last) {
        phase = 0;
        tap_first = (tap_first + 1) % TAPS;
        --tap_count;
    }
}

// ---- Buttons ----
static const uint8_t mouse_button[8] = {[SW_LEFT] = 1, [SW_RIGHT] = 2, [SW_MIDDLE] = 4, [SW_BACK] = 8,
                                        [SW_FORWARD] = 16}; // USB buttons 4 and 5 are back and forward

void debounce_set(uint8_t samples) {
    debounce = samples < 1 ? 1 : samples > 30 ? 30 : samples;
}

void report_interval(uint8_t ms) {
    diag.interval = ms ? ms : 1;
}

const uint32_t *layout_page(unsigned page) {
    return page < LAYOUT_PAGES ? storage_page(page) : 0;
}

bool layout_page_write(unsigned page, const uint32_t *words, unsigned count) {
    return page < LAYOUT_PAGES && storage_replace(page, words, count);
}

uint8_t switches_held(void) {
    return held & ~silent;
}

void cancel_held(uint8_t switches) {
    passed &= ~switches;
}

// After suspend or a bus reset. Switches that are down at the next tick stay silent.
void inputs_reset(void) {
    tap_count = phase = 0;
    settled = false;
    passed = 0;
    silent = 0xff;
    wheel_stop();
    on_suspend(true);
}


// Once per tick. s already contains signed X, Y and wheel deltas.
void process_input(Sample *s, uint8_t raw, uint32_t ms) {
    on_tick(ms);
    uint8_t old = held;
    for (unsigned i = 0; i < 8; ++i) {
        if (!((held ^ raw) & BIT(i)))
            unsteady[i] = 0;
        else if (++unsteady[i] >= debounce) {
            held ^= BIT(i);
            unsteady[i] = 0;
        }
    }
    uint8_t changed = held ^ old;
    if ((changed & held) && on_press(changed & held))
        silent |= changed & held; // the layout took these presses: nothing until released
    for (unsigned i = 0; i < 8; ++i) {
        uint8_t bit = BIT(i);
        if (!(changed & bit))
            continue;
        bool down = held & bit;
        if (silent & bit) {
            if (!down)
                silent &= ~bit;
            continue;
        }
        bool kept = on_button(i, down);
        if (!down) {
            passed &= ~bit;
            continue;
        }
        if (!kept && mouse_button[i])
            passed |= bit;
    }
    silent &= held;
    s->buttons = 0;
    for (unsigned i = 0; i < 8; ++i)
        if (passed & held & BIT(i))
            s->buttons |= mouse_button[i];
    on_motion(s);
}

// About 100 frames/s. The timer handles multiplexing and PWM in the background.
void draw(RGB pixels[PIXELS], RGB *indicator, uint32_t ms) {
    if (direct) {
        for (unsigned i = 0; i < PIXELS; ++i)
            pixels[i] = frame[i];
        *indicator = frame[PIXELS];
        return;
    }
    *indicator = (RGB){0}; // PA0–PA2 output has no identified visible LED on this unit.
    draw_lights(pixels, indicator, ms);
}

// MI_02 feature OUT -> GET_FEATURE. PCPI + one CPI code byte + three zeroes sets the CPI until the
// layout changes it.
void control_packet(const uint8_t b[8], uint8_t response[8]) {
    for (unsigned i = 0; i < 8; ++i)
        response[i] = 0;
    if (on_feature(b, response))
        return;
    if (b[0] != 'P' || b[1] != 'C' || b[2] != 'P' || b[3] != 'I' || b[4] >= 240 || b[5] || b[6] ||
        b[7] || !usb_awake() || !sensor_free()) {
        response[0] = 0xff;
        return;
    }
    cpi_set(b[4]);
    // Leaving response[0] at zero returns the live diagnostic prefix, including CPI.
}

// MI_02 interrupt OUT -> IN. One request at a time. docs/board.md lists them.
static uint8_t reply_packet[64];
static bool pending_reply;

static bool sensor_register_allowed(uint8_t reg) {
    // ID, image statistics and the settings registers, see docs/sensor.md.
    // Motion registers can consume counts. Leave burst and capture commands alone.
    return reg <= 0x01 || (reg >= 0x07 && reg <= 0x0d) || (reg >= 0x0f && reg <= 0x11) ||
           (reg >= 0x14 && reg <= 0x1c) || reg == 0x24 || reg == 0x2a || reg == 0x2b ||
           reg == 0x2c || reg == 0x2f || reg == 0x3f || reg == 0x42 || reg == 0x63;
}

static bool read_sensor_report(uint8_t report[64]) {
    unsigned count = report[4];
    if (!count || count > 8 || !usb_awake() || !sensor_free())
        return false;
    for (unsigned i = 0; i < count; ++i)
        if (!sensor_register_allowed(report[5 + i]))
            return false;
    for (unsigned i = 0; i < count; ++i)
        report[5 + count + i] = sensor_read(report[5 + i]);
    return true;
}


static bool tune_sensor(uint8_t report[64]) {
    if (!usb_awake() || !sensor_free())
        return false;
    uint8_t reg = report[4], value = report[5];
    uint8_t *setting, mask;
    if (reg == 0x63 && (value == 2 || value == 3)) {
        setting = &lift_setting;
        mask = 3;
    } else if (reg == 0x42 && (value == 0 || value == 0x80)) {
        setting = &snap_setting;
        mask = 0x80;
    } else {
        return false;
    }
    report[6] = write_sensor_option(reg, mask, value);
    if (report[6] == value)
        *setting = value;
    return true;
}

void packet_reset(void) {
    inputs_reset();
    pending_reply = false;
}

// Opcode 24 reads memory and writes nothing: the whole 64 KiB of flash, the loader's included, and
// the 48 bytes of option bytes, which say whether pages are locked. Other addresses stop the chip:
// reading the option bytes further sent it to the loader. Request: address u32 at byte 4, length up to 48 at byte 8. Reply:
// the same, status at byte 9 (0 read, 1 refused), the bytes from byte 16.
enum { FLASH_END = 0x10000, OPTIONS = 0x1ff00000, OPTIONS_END = 0x1ff00030, READ_MOST = 48 };
#ifdef HOST_TEST
const uint8_t *test_memory(uint32_t address);
#define MEMORY(address) (*test_memory(address))
#else
#define MEMORY(address) (*(const volatile uint8_t *)(uintptr_t)(address))
#endif

static void read_memory(uint8_t r[64]) {
    uint32_t address = r[4] | r[5] << 8 | r[6] << 16 | (uint32_t)r[7] << 24, end = address + r[8];
    bool inside = (end <= FLASH_END) || (address >= OPTIONS && end <= OPTIONS_END);
    r[9] = r[8] > READ_MOST || end < address || !inside;
    for (unsigned i = 0; !r[9] && i < r[8]; ++i)
        r[16 + i] = MEMORY(address + i);
}

bool send_packet(const uint8_t data[64]) {
    if (pending_reply)
        return false;
    for (unsigned i = 0; i < 64; ++i)
        reply_packet[i] = data[i];
    pending_reply = true;
    return true;
}

#ifndef LAYOUT_NAME
#define LAYOUT_NAME "test"
#endif

// Opcode 26: which layout and which features this build has. Byte 8: 4 wheel log, 16 wheel filter,
// 32 smooth scrolling, and the bits the layout adds. From byte 9: the layout's name.
// Bytes 40-43: where this image ends in flash, so that a flasher knows what it must not erase.
#ifndef HOST_TEST
extern uint32_t _load, _data, _edata; // a970.ld
#endif
#ifdef FIRMWARE_CKSUM
// In a check build: the POSIX cksum and length of the firmware built with it, behind a tag that
// a970 finds in the image, so that a check build vouches for no other firmware. See the Makefile.
const struct {
    char tag[12];
    uint32_t cksum, length;
} check_pair = {"A970 PAIR 1", FIRMWARE_CKSUM, FIRMWARE_LENGTH};
#endif

static void identify(uint8_t r[64]) {
    r[8] = layout_parts()
#ifdef WITH_WHEEL_LOG
           | 4
#endif
#ifdef WITH_WHEEL_FILTER
           | 16
#endif
#ifdef WITH_WHEEL_SMOOTH
           | 32
#endif
        ;
    const char *name = LAYOUT_NAME;
    for (unsigned i = 0; i < 24 && name[i]; ++i)
        r[9 + i] = name[i];
#ifndef HOST_TEST
    put32(r + 40, (uint32_t)(uintptr_t)&_load + (uint32_t)((uintptr_t)&_edata - (uintptr_t)&_data));
#endif
#ifdef FIRMWARE_CKSUM
    // Read through volatile, so that the record stays in the image instead of folding into code.
    const volatile __typeof__(check_pair) *pair = &check_pair;
    put32(r + 44, pair->cksum);
    put32(r + 48, pair->length);
#endif
}

bool packet_out(const uint8_t b[64]) {
    if (pending_reply)
        return false;
    uint8_t copy[64];
    for (unsigned i = 0; i < 64; ++i)
        copy[i] = b[i];
    if (usb_awake() && on_packet(copy))
        return true; // the layout answers with send_packet() if at all
    if (b[0] != 'P' || b[1] != 'L' || b[2] != 'Y')
        return false;
    for (unsigned i = 0; i < 64; ++i)
        reply_packet[i] = b[i];
    switch (b[3]) {
    case 0: // echo
        break;
    case 1: // replace all 12 pixels and the indicator in a single packet
        for (unsigned i = 0; i <= PIXELS; ++i)
            frame[i] = (RGB){b[4 + i * 3], b[5 + i * 3], b[6 + i * 3]};
        direct = true;
        break;
    case 2:
        direct = false;
        break;
    case 3:
        if (!read_sensor_report(reply_packet))
            return false;
        break;
    case 5:
        if (!tune_sensor(reply_packet))
            return false;
        break;
    case 24:
        read_memory(reply_packet);
        break;
    case 26:
        for (unsigned i = 4; i < 64; ++i)
            reply_packet[i] = 0;
        identify(reply_packet);
        break;
    case 18:
        if (!wheel_packet(reply_packet))
            return false;
        break;
#if TRIAL_MS
    case 0x7f: // timed builds only: hang to prove the stall watchdog reaches the loader
        for (;;) {
        }
#endif
    default:
        return false;
    }
    pending_reply = true;
    return true;
}

bool packet_in(uint8_t data[64]) {
    if (!pending_reply)
        return wheel_stream(data) || on_stream(data);
    for (unsigned i = 0; i < 64; ++i)
        data[i] = reply_packet[i];
    pending_reply = false;
    return true;
}
