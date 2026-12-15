// Scroll wheel. A timer samples both encoder contacts 10,000 times a second and filters out
// contact noise, so nothing depends on how long the main loop waits for the sensor. The main loop
// turns filtered states into steps of one notch. The core turns steps into high-resolution
// scroll units when the PC supports them (120 units = 1 notch).
#include "board.h"
#include "app.h"

#define TIMER(off) REG(0x40077000u + (off)) // BFTM1
#define TIMER_IRQ BIT(18)
enum {
    SAMPLE_US = 100,
#ifdef WITH_WHEEL_FILTER
    HOLD = 20,             // net samples a contact must spend in its new state: 2 ms
#else
    HOLD = 1,              // take every change as it comes
#endif
    QUEUE_SIZE = 64,       // power of two, far more than one main loop pass produces
    SAME_WAY_MS = 100,     // both contacts changed at once: assume the wheel kept rolling
    TURN_BACK_MS = 40,     // no finger reverses a rolling wheel faster than this
};

// Queue entries: micros() << 4 | filtered pins << 2 | raw pins.
static volatile uint32_t queued[QUEUE_SIZE];
static volatile uint8_t queue_in, queue_out, queue_lost;
static volatile uint8_t raw_pins, held_pins;
static volatile bool want_raw; // also queue raw changes, for the log
volatile uint32_t wheel_flips;
uint32_t wheel_changes;
// Uses until test_until are the tests', not the user's: the counters leave them out.
static uint32_t test_until;
static bool tested;

bool wheel_testing(void) {
    return tested && (int32_t)(ticks - test_until) < 0;
}
static uint8_t level[2];       // 0..HOLD per contact

// A worn contact flickers for milliseconds around each change, but spends most of that time in the
// right state. Each contact has an up/down counter and only changes state at either end of it.
void wheel_irq(void) {
    TIMER(4) = 0;
    uint8_t pins = encoder(), held = held_pins;
    for (unsigned i = 0; i < 2; ++i) {
        if (pins >> i & 1) {
            if (level[i] < HOLD && ++level[i] == HOLD)
                held |= BIT(i);
        } else if (level[i] && !--level[i]) {
            held &= ~BIT(i);
        }
    }
    if (pins != raw_pins && !wheel_testing())
        ++wheel_flips;
    bool changed = held != held_pins || (want_raw && pins != raw_pins);
    raw_pins = pins;
    held_pins = held;
    if (!changed)
        return;
    if ((uint8_t)(queue_in - queue_out) == QUEUE_SIZE) {
        ++queue_lost;
        return;
    }
    queued[queue_in % QUEUE_SIZE] = micros() << 4 | held << 2 | pins;
    ++queue_in;
}

// The wheel rests at 00 and 11, as V108 counts it. Rolling away from the hand goes
// 00, 01, 11, 10, 00. A notch counts when the wheel arrives at the other rest state.
static const uint8_t next_state[2][4] = {{1, 3, 0, 2}, {2, 0, 3, 1}}; // away, toward the hand
static uint8_t previous, endpoint;

static int8_t quarter_turn(uint8_t pins) {
    uint8_t from = previous;
    previous = pins;
    if (pins == 1 || pins == 2 || pins == endpoint)
        return 0;
    bool whole = (endpoint ^ pins) == 3; // not after starting over between two rest states
    endpoint = pins;
    return !whole ? 0 : (from ^ pins) == 2 ? 1 : -1;
}

static int8_t wheel_step(uint8_t pins, uint32_t ms) {
    static int8_t direction;
    static uint32_t last;
    static bool against; // one step the other way was dropped
    int8_t step = 0;
    if ((previous ^ pins) == 3) {
        if (!direction || ms - last > SAME_WAY_MS) {
            previous = endpoint = pins; // direction unknown, start over from here
            return 0;
        }
        step = quarter_turn(next_state[direction < 0][previous]);
    }
    step += quarter_turn(pins);
    if (!step)
        return 0;
#ifdef WITH_WHEEL_FILTER
    bool turned = direction && step != direction && ms - last < TURN_BACK_MS;
#else
    bool turned = false;
#endif
    if (turned && !against) {
        against = true;
        return 0;
    }
    direction = step;
    last = ms;
    against = false;
    // A second step the other way: the first notch of this roll was the noise. Count the step that
    // was dropped too, which takes that notch back.
    return turned ? 2 * step : step;
}

void wheel_init(void) {
    raw_pins = held_pins = previous = endpoint = diag.encoder = encoder();
    for (unsigned i = 0; i < 2; ++i)
        level[i] = raw_pins >> i & 1 ? HOLD : 0;
    CK(0x30) |= BIT(17); // BFTM1 clock
    TIMER(0) = 0;
    TIMER(4) = 0;
    TIMER(8) = 0;
    TIMER(12) = 48 * SAMPLE_US - 1;
    TIMER(0) = 5; // interrupt, repeat, enable
    REG(0xe000e280) = TIMER_IRQ;
    REG(0xe000e100) = TIMER_IRQ;
}

#ifdef WITH_WHEEL_LOG
// Contact log, PLY 0x93 packets. Entries as in the queue above.
enum { LOG = 96, LOG_PACKET = 14 };
static uint32_t entries[LOG], log_until;
static unsigned log_head, log_count;
static uint8_t log_lost;
static int8_t inject_left;
static uint8_t inject_gap;
static uint32_t inject_at;

// Electrical self-test: the MCU pulls its own encoder pins low in the order the wheel would.
// It only starts with both contacts open and never drives high, so a closing contact is harmless.
static struct {
    int16_t left; // changes, signed
    uint8_t gap, state;
    bool noisy;   // flicker the changing contact for the first millisecond, like a worn one
    uint32_t at;
} drive;

static void drive_pins(uint8_t state) {
    REG(0x400b4000) = (REG(0x400b4000) & ~0x30u) | (uint32_t)(state ^ 3) << 4;
}

static bool drive_start(int8_t cycles, uint8_t gap, bool noisy) {
    if (drive.left || raw_pins != 3 || held_pins != 3)
        return false;
    REG(0x400b4028) = 0x30; // PC4 and PC5 output low once they become outputs
    drive.left = 4 * cycles, drive.gap = gap, drive.state = 3, drive.at = ticks, drive.noisy = noisy;
    return true;
}

static void drive_step(void) {
    static uint8_t before = 3;
    uint32_t since = ticks - drive.at;
    if (drive.left && (int32_t)since >= 0) {
        before = drive.state;
        drive.state = next_state[drive.left < 0][drive.state];
        drive.left += drive.left < 0 ? 1 : -1;
        drive.at = ticks + drive.gap;
        drive_pins(drive.state);
    } else if (drive.noisy) {
        if (drive.left && drive.gap + since < 2) { // the first two ticks after a change
            drive_pins(REG(0xe000e018) >> 5 & 1 ? before : drive.state);
        } else {
            drive_pins(drive.state);
            drive.noisy = drive.left;
        }
    }
}

static uint8_t press_mask;
static uint32_t press_until;

static void testing_for(uint32_t ms) {
    uint32_t until = ticks + ms + 300;
    if (!wheel_testing() || (int32_t)(until - test_until) > 0)
        test_until = until;
    tested = true;
}

uint8_t test_switches(uint32_t ms) {
    if ((int32_t)(ms - press_until) >= 0)
        press_mask = 0;
    return press_mask;
}

static void log_entry(uint32_t e) {
    if (!want_raw)
        return;
    if (log_count == LOG) {
        if (log_lost < 255)
            ++log_lost;
        return;
    }
    entries[(log_head + log_count++) % LOG] = e;
}
#endif

// Changed live by opcode 18 and kept in flash by play.c. Zero tau and boost give stock scrolling.
WheelTune wheel_tune = {.tau = 30, .boost = 35, .start = 45, .full = 90, .inertia = 0, .period = 4};
#define tune wheel_tune
static int32_t units_total, steps_total;

int8_t wheel_poll(void) {
    int8_t steps = 0;
#ifdef WITH_WHEEL_LOG
    drive_step();
#endif
    while (queue_out != queue_in) {
        uint32_t e = queued[queue_out % QUEUE_SIZE];
        ++queue_out;
        uint8_t held = e >> 2 & 3;
        if (held != diag.encoder) {
            diag.encoder = held;
            wheel_changes += !wheel_testing();
            steps += wheel_step(held, ticks);
        }
#ifdef WITH_WHEEL_LOG
        log_entry(e);
#endif
    }
    steps_total += steps;
#ifdef WITH_WHEEL_LOG
    if (inject_left && (int32_t)(ticks - inject_at) >= 0) {
        int8_t direction = inject_left > 0 ? 1 : -1;
        inject_left -= direction;
        inject_at = ticks + inject_gap;
        steps += direction;
    }
#endif
    return steps;
}

// Two one-pole stages in series: the speed starts and ends at zero, with no jumps. Work is in
// 1/256 unit. Shares round away from zero, so both stages empty completely and the sum is exact.
static int32_t stage[2], coast, outbox;
static uint8_t calm; // slow notches in a row
static bool plain;   // each notch one plain report

void wheel_plain(bool on) {
    plain = on;
}

static int32_t share(int32_t waiting) {
    int32_t round = tune.tau - 1;
    return (waiting + (waiting > 0 ? round : waiting < 0 ? -round : 0)) / tune.tau;
}

void wheel_stop(void) {
    stage[0] = stage[1] = coast = outbox = 0;
}

// Ends a long coast. A short tail finishes, so that single notches keep their exact length.
void wheel_brake(void) {
    int32_t waiting = stage[0] + stage[1];
    if (coast || waiting > 120 * 256 || waiting < -120 * 256)
        wheel_stop();
}

// Extra distance in 1/256 of the normal one, after the next notch in the same direction. The curve
// is flat at zero up to the start speed and at the full boost from the full speed on, with a smooth
// rise between them. Speed is averaged over two gaps, because the two contacts close unevenly.
static uint32_t boost_for(uint32_t gap) {
    static uint32_t last_gap;
    if (gap > 250) { // the first notch of a roll has no speed yet
        last_gap = calm = 0;
        return 0;
    }
    uint32_t speed = 32000 / (gap + (last_gap ? last_gap : gap)); // notches per second, times 16
    last_gap = gap;
    if (speed <= tune.start * 16u) {
        if (calm < 255)
            ++calm;
        return 0;
    }
    calm = 0;
    uint32_t s = 256;
    if (speed < tune.full * 16u)
        s = (speed - tune.start * 16u) * 256 / ((tune.full - tune.start) * 16u);
    s = s * s * (768 - 2 * s) >> 16; // smoothstep, 0..256
    return tune.boost * s / 10;
}

// Once per tick after process_input(). Returns units to add to the report.
int16_t wheel_smooth(int8_t steps, uint32_t ms) {
    static uint32_t last_step, last_out;
    static int8_t last_direction;
#ifdef WITH_WHEEL_SMOOTH
    if (plain) { // games count reports, so each notch is a single plain one
        units_total += 120 * steps;
        return 120 * steps;
    }
#else
    (void)plain;
    units_total += 120 * steps;
    return 120 * steps;
#endif
    if (steps) {
        int8_t direction = steps > 0 ? 1 : -1;
        uint32_t gap = ms - last_step;
        if (direction != last_direction) {
            wheel_brake();
            gap = 1000;
        }
        stage[0] += 120 * 256 * steps;
        int32_t extra = 120 * steps * (int32_t)boost_for(gap);
        if (tune.inertia)
            coast += extra;
        else
            stage[0] += extra;
        // A flick ends with at most two slow notches. More than that is calm scrolling again.
        if (calm >= 4)
            coast = 0;
        last_step = ms;
        last_direction = direction;
    }
    if (coast) { // slows down in proportion to its speed, plus a constant part that ends it cleanly
        int32_t move = coast / (tune.inertia * 10) + (coast > 0 ? 32 : -32);
        if ((move ^ coast) < 0 || (coast > 0 ? move > coast : move < coast))
            move = coast;
        coast -= move;
        stage[0] += move;
    }
    int32_t moved = stage[0];
    if (tune.tau) {
        moved = share(stage[0]);
        stage[0] -= moved;
        stage[1] += moved;
        moved = share(stage[1]);
        stage[1] -= moved;
    } else {
        stage[0] = 0;
        moved += stage[1];
        stage[1] = 0;
    }
    outbox += moved;
    if (ms - last_out < tune.period)
        return 0;
    int32_t out = outbox / 256;
    if (!out)
        return 0;
    last_out = ms;
    outbox -= out * 256;
    units_total += out;
    return out;
}

bool wheel_set(const WheelTune *t) {
    if (!t->period || !t->start || t->full <= t->start || t->boost > 100)
        return false;
    tune = *t;
    wheel_stop();
    return true;
}

// Opcode 18. Byte 4 selects the action, the reply always carries the state from byte 12 on.
bool wheel_packet(uint8_t r[64]) {
    switch (r[4]) {
    case 0: // status
        break;
    case 2: // settings
        if (!wheel_set((const WheelTune *)(const void *)(r + 5)))
            return false;
        break;
#ifdef WITH_WHEEL_LOG
    case 1: // stream contact changes for r[5] seconds, 0 stops
        if (!want_raw) // a renewal keeps what is queued
            log_count = log_lost = 0;
        want_raw = r[5];
        log_until = ticks + r[5] * 1000u;
        break;
    case 3: // r[5] test notches, signed, one every r[6] ms
        inject_left = r[5], inject_gap = r[6], inject_at = ticks;
        testing_for((uint32_t)(r[5] < 128 ? r[5] : 256 - r[5]) * r[6]);
        break;
    case 6: // hold the switches in r[5] down for r[6] ms
        press_mask = r[5], press_until = ticks + r[6];
        testing_for(r[6]);
        break;
    case 5: // drive the pins through r[5] full cycles, signed, one change every r[6] ms, r[7]: noisy
        if (!drive_start(r[5], r[6], r[7]))
            return false;
        testing_for(4u * (r[5] < 128 ? r[5] : 256 - r[5]) * r[6]);
        break;
#endif
    default:
        return false;
    }
    r[12] = usb_fine_wheel();
    *(WheelTune *)(void *)(r + 13) = tune;
    r[19] = held_pins << 2 | raw_pins;
    put32(r + 20, steps_total);
    put32(r + 24, units_total);
    put32(r + 28, micros());
    r[32] = queue_lost;
    return true;
}

#ifdef WITH_WHEEL_LOG
bool wheel_stream(uint8_t data[64]) {
    if (want_raw && (int32_t)(ticks - log_until) > 0)
        want_raw = false;
    if (!log_count ||
        (log_count < LOG_PACKET && ((micros() << 4) - entries[log_head]) >> 4 < 8000))
        return false;
    unsigned n = log_count < LOG_PACKET ? log_count : LOG_PACKET;
    for (unsigned i = 0; i < 64; ++i)
        data[i] = 0;
    data[0] = 'P', data[1] = 'L', data[2] = 'Y', data[3] = 0x93;
    data[4] = n, data[5] = log_lost, data[6] = queue_lost, data[7] = held_pins << 2 | raw_pins;
    for (unsigned i = 0; i < n; ++i)
        put32(data + 8 + 4 * i, entries[(log_head + i) % LOG]);
    log_head = (log_head + n) % LOG;
    log_count -= n;
    log_lost = 0;
    return true;
}
#else
bool wheel_stream(uint8_t data[64]) {
    (void)data;
    return false;
}
#endif
