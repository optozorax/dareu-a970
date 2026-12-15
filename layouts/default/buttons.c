#include "default.h"

// Buttons, wheel, DPI stages, macros and the settings commands of the default layout. Inputs 0..7
// are physical switches. 8 and 9 are wheel up/down, 10 is the
// three-main-button chord. 11..15 provide a layer while a shift key is held.
static uint8_t stable, locked, held_dpi = 255;
static bool long_press;
static uint32_t pressed_at[8], pulse_end, step_end;
static Action pulse, step;
static uint8_t step_index, macro_start, repeats, trigger;
static bool macro_running, until_press, stage_changed;
static int32_t frac_x, frac_y;
static uint16_t resolution;
static unsigned factor;
static uint8_t previous_keys[16], previous_system;
static uint16_t previous_media;
static uint8_t last_stage;
bool lights_muted;

bool action_valid(Action a) {
    switch (a.kind) {
    case MOUSE:
        return a.a >= 1 && a.a <= 5;
    case REPEAT_CLICK:
        return a.a >= 1 && a.a <= 5 && a.b >= 8;
    case KEY:
        return a.a < 224 && a.c < 224;
    case MEDIA:
        return a.b < 3;
    case SYSTEM:
        return a.a < 8;
    case DPI_SET:
    case DPI_HOLD:
        return a.a < STAGES;
    case PROFILE_SET:
        return a.a < PROFILES;
    case MACRO:
        return a.a <= STEPS && a.c <= 3; // STEPS: a macro whose steps have not arrived yet
    default:
        return a.kind <= SHIFT;
    }
}

static void stop_macro(void) {
    step = (Action){0};
    macro_running = false;
}

void select_profile(unsigned id) {
    if (id >= PROFILES)
        return;
    active = id;
    locked = stable;
    held_dpi = 255;
    pulse = (Action){0};
    stop_macro();
    lights_muted = false;
    stage_changed = true;
    frac_x = frac_y = 0;
}

void layout_init(void) {
    profiles_init();
    select_profile(active);
    controls_update();
}

// After waking up, as the original did.
void on_suspend(bool sleeping) {
    original_reset();
    if (!sleeping) {
        select_profile(active);
        controls_update();
    }
}

static void set_resolution(unsigned dpi) {
    // Native sensor settings are in 50-count increments. For high values,
    // choose a nearby half-resolution code and scale with a signed remainder.
    unsigned units = dpi / 50;
    if (units > 240)
        units = (units + 1) / 2;
    resolution = dpi;
    factor = units * 50;
    cpi_set(units - 1);
    frac_x = frac_y = 0;
}

void controls_update(void) {
    Profile *p = &current;
    unsigned stage = held_dpi < STAGES ? held_dpi : p->stage;
    if (stage_changed || stage != last_stage) {
        set_resolution(p->dpi[stage]);
        stage_changed = false;
        last_stage = stage;
    }
    debounce_set(p->debounce);
    report_interval(p->rate);
    diag.api = 2;
    diag.profile = active;
    diag.stage = stage;
    diag.effect = lights_muted ? OFF : p->light.effect;
    diag.brightness = p->light.brightness;
    diag.speed = p->light.speed;
    diag.dpi = resolution;
}

static void move_stage(int delta, bool wrap) {
    int pos = current.stage;
    for (int n = 0; n < STAGES; n++) {
        pos += delta;
        if (pos < 0 || pos >= STAGES) {
            if (!wrap)
                return;
            pos = pos < 0 ? STAGES - 1 : 0;
        }
        if (current.mask & BIT(pos)) {
            current.stage = pos;
            stage_changed = true;
            return;
        }
    }
}

static void push(Action a, unsigned source, uint32_t ms) {
    Profile *p = &current;
    switch (a.kind) {
    case DPI_NEXT:
        move_stage(1, true);
        break;
    case DPI_UP:
        move_stage(1, false);
        break;
    case DPI_DOWN:
        move_stage(-1, false);
        break;
    case DPI_SET:
        if (p->mask & BIT(a.a)) {
            p->stage = a.a;
            stage_changed = true;
        }
        break;
    case LIGHT_NEXT: {
        // Physical mode button follows V108's 4 -> 0 -> 2 -> 1 -> 3 -> 4 cycle.
        static const uint8_t next[] = {NEON, CYCLE, BREATH, RAINBOW, STATIC};
        p->light.effect = p->light.effect < 5 ? next[p->light.effect] : RAINBOW;
        lights_muted = false;
        break;
    }
    case LIGHT_TOGGLE:
        lights_muted = !lights_muted;
        break;
    case BRIGHTER:
        if (p->light.brightness < 50)
            ++p->light.brightness;
        break;
    case DIMMER:
        if (p->light.brightness)
            --p->light.brightness;
        break;
    case PROFILE_NEXT:
        select_profile((active + 1) % PROFILES);
        break;
    case PROFILE_SET:
        select_profile(a.a);
        break;
    case RATE_NEXT:
        p->rate = p->rate == 8 ? 1 : p->rate * 2;
        break;
    case MACRO:
        if (a.a >= STEPS)
            break;
        trigger = source;
        macro_running = true;
        macro_start = step_index = a.a;
        repeats = a.c >= 2 ? 0 : a.b;
        until_press = a.c == 2;
        step_end = ms;
        break;
    default:
        break;
    }
}

static void advance_macro(uint32_t ms) {
    if (!macro_running)
        return;
    if (!repeats && !until_press && (trigger >= 8 || !(stable & BIT(trigger)))) {
        stop_macro();
        return;
    }
    if ((int32_t)(ms - step_end) < 0)
        return;
    if (step_index >= STEPS || !current.steps[step_index].ms) {
        if (repeats == 1 || !current.steps[macro_start].ms) {
            stop_macro();
            return;
        }
        if (repeats)
            --repeats;
        step_index = macro_start;
    }
    Step s = current.steps[step_index++];
    step = (Action){s.kind, s.a, s.b, 0};
    // Give the host the opportunity to consume each press and release.
    step_end = ms + (s.ms <= current.rate ? current.rate + 1 : s.ms);
}

typedef struct {
    uint8_t keys[16], n, system, buttons;
    uint16_t media;
    int wheel, pan;
} Output;
static void add(Output *o, Action a) {
    switch (a.kind) {
    case MOUSE:
        o->buttons |= BIT(a.a - 1);
        break;
    case KEY:
        o->keys[1] |= a.b;
        for (unsigned j = 0; j < 2; j++) {
            uint8_t key = j ? a.c : a.a;
            unsigned i = 0;
            while (i < o->n && o->keys[2 + i] != key)
                i++;
            if (key && i == o->n && o->n < 14)
                o->keys[2 + o->n++] = key;
        }
        break;
    case MEDIA:
        o->media = a.a | (a.b << 8);
        break;
    case SYSTEM:
        o->system |= a.a;
        break;
    case SCROLL:
        o->wheel += (int8_t)a.a;
        break;
    case PAN:
        o->pan += (int8_t)a.a;
        break;
    default:
        break;
    }
}

static void send_aux(Output *o) {
    o->keys[0] = 1;
    previous_keys[0] = 1;
    for (unsigned i = 1; i < 16; i++)
        if (previous_keys[i] != o->keys[i]) {
            if (send_keyboard(o->keys, 16))
                for (unsigned j = 1; j < 16; j++)
                    previous_keys[j] = o->keys[j];
            return;
        }
    if (previous_media != o->media) {
        uint8_t report[] = {3, o->media, o->media >> 8};
        if (send_keyboard(report, sizeof report))
            previous_media = o->media;
    } else if (previous_system != o->system) {
        uint8_t report[] = {2, o->system};
        if (send_keyboard(report, sizeof report))
            previous_system = o->system;
    }
}

static int scaled(int v, unsigned pct, int32_t *remainder) {
    // Bounded by 32768 * 200 * 360, so split ratios before multiplying.
    int divisor = 100 * (int)(factor / 50);
    int num = v * (int)pct;
    int whole = num / divisor;
    int rest = (num - whole * divisor) * (int)(resolution / 50) + *remainder;
    *remainder = rest % divisor;
    int out = whole * (int)(resolution / 50) + rest / divisor;
    return out > 32767 ? 32767 : out < -32767 ? -32767 : out;
}

static int8_t scroll_limit(int x) {
    return x > 127 ? 127 : x < -127 ? -127 : x;
}

// The core keeps every switch from the PC; this layout makes the buttons itself.
bool on_button(uint8_t button, bool pressed) {
    (void)button, (void)pressed;
    return true;
}

// Each millisecond, from the switches that the core has debounced.
void on_motion(Sample *s) {
    uint32_t ms = ticks;
    uint8_t old = stable;
    stable = switches_held();
    profiles_tick(!(s->x || s->y || s->wheel || stable || macro_running));
    locked &= stable;
    uint8_t down = stable & ~locked, edges = down & ~old;
    if (edges && macro_running && until_press) {
        stop_macro(); // the press that ends a looping macro does nothing else
        locked |= edges;
        down &= ~edges;
        edges = 0;
    }
    held_dpi = 255;
    Output out = {0};
    bool shift = false;
    for (unsigned i = 0; i < 8; i++)
        if ((down & BIT(i)) && current.map[i].kind == SHIFT)
            shift = true;
    if ((old & 128) && !(stable & 128)) {
        if (!long_press && current.map[7].kind == LIGHT_NEXT)
            push(current.map[7], 7, ms);
        long_press = false;
    }
    if ((down & 7) == 7 && current.map[10].kind) {
        if ((old & 7) != 7)
            push(current.map[10], 10, ms);
        add(&out, current.map[10]);
        down &= ~7;
    }
    for (unsigned i = 0; i < 8; i++) {
        if (!(down & BIT(i)))
            continue;
        Action a = current.map[(shift && i < 5 && current.map[i].kind != SHIFT) ? i + 11 : i];
        if (edges & BIT(i)) {
            pressed_at[i] = ms;
            if (i != 7 || a.kind != LIGHT_NEXT)
                push(a, i, ms);
            if (locked & BIT(i))
                break;
        }
        if (a.kind == DPI_HOLD)
            held_dpi = a.a;
        else if (a.kind == REPEAT_CLICK) {
            if ((ms - pressed_at[i]) % a.b < a.b / 2)
                out.buttons |= BIT(a.a - 1);
        } else if ((a.kind != SCROLL && a.kind != PAN) || (edges & BIT(i)))
            add(&out, a);
        if (i == 7 && a.kind == LIGHT_NEXT && ms - pressed_at[i] >= 3000 && !long_press) {
            lights_muted = !lights_muted;
            long_press = true;
        }
    }
    if (s->wheel) {
        Action a = current.map[s->wheel > 0 ? 8 : 9];
        // Two notches at once when the filter takes a wrong one back. A key is tapped once for both.
        for (int n = s->wheel > 0 ? s->wheel : -s->wheel; n; --n) {
            push(a, 8, ms);
            if (a.kind == SCROLL || a.kind == PAN)
                add(&out, a);
        }
        if (a.kind >= MOUSE && a.kind <= SYSTEM) {
            pulse = a;
            pulse_end = ms + 15;
        }
    }
    if ((int32_t)(ms - pulse_end) >= 0)
        pulse = (Action){0};
    add(&out, pulse);
    advance_macro(ms);
    add(&out, step);
    send_aux(&out);
    controls_update();
    original_tick();
    s->buttons = out.buttons;
    s->wheel = scroll_limit(out.wheel * current.wheel * ((current.options & 1) ? -1 : 1));
    s->pan = scroll_limit(out.pan * current.wheel);
    s->x = scaled(s->x, current.x, &frac_x);
    s->y = scaled(s->y, current.y, &frac_y);
    if (current.options & 2)
        s->x = -s->x;
    if (current.options & 4)
        s->y = -s->y;
}

// MI_02 feature. Byte 1 bit 7 requests a read. Successful replies include
// the value actually stored. Errors return opcode ff and the rejected opcode.
static bool setting(uint8_t op, uint8_t i, const uint8_t *in, uint8_t *out, bool write) {
    Profile *p = &current;
    switch (op) {
    case 1:
        if (write) {
            if (i >= PROFILES)
                return false;
            select_profile(i);
        }
        out[0] = active;
        return true;
    case 2:
        if (write) {
            if (in[0] > DIRECT || in[1] >= 8 || in[2] > 50 || !in[3] || in[3] > 10 || in[4] > 1)
                return false;
            p->light = (Light){in[0], in[1], in[2], in[3], in[4]};
            lights_muted = false;
        }
        for (unsigned k = 0; k < 5; k++)
            out[k] = ((uint8_t *)&p->light)[k];
        return true;
    case 3:
        if (i >= STAGES)
            return false;
        if (write) {
            unsigned n = in[0] | in[1] << 8;
            if (!n || n > 18000 || n % 50)
                return false;
            p->dpi[i] = n;
            p->indicator[i] = (RGB){in[2], in[3], in[4]};
            if (i == p->stage)
                stage_changed = true;
        }
        out[0] = p->dpi[i];
        out[1] = p->dpi[i] >> 8;
        out[2] = p->indicator[i].r;
        out[3] = p->indicator[i].g;
        out[4] = p->indicator[i].b;
        return true;
    case 4:
        if (write) {
            if ((in[0] != 1 && in[0] != 2 && in[0] != 4 && in[0] != 8) || in[1] > 200 ||
                in[2] > 200 || !in[3] || in[3] > 30 || !in[4] || in[4] > 10)
                return false;
            p->rate = in[0];
            p->x = in[1];
            p->y = in[2];
            p->debounce = in[3];
            p->wheel = in[4];
        }
        out[0] = p->rate;
        out[1] = p->x;
        out[2] = p->y;
        out[3] = p->debounce;
        out[4] = p->wheel;
        return true;
    case 5:
        if (i >= INPUTS)
            return false;
        if (write) {
            Action a = {in[0], in[1], in[2], in[3]};
            if (!action_valid(a))
                return false;
            p->map[i] = a;
            locked |= stable;
        }
        for (unsigned k = 0; k < 4; k++)
            out[k] = ((uint8_t *)&p->map[i])[k];
        return true;
    case 6:
        if (i >= STEPS)
            return false;
        if (write) {
            if (in[0] > SYSTEM || !action_valid((Action){in[0], in[1], in[2], 0}))
                return false;
            stop_macro();
            p->steps[i] = (Step){in[0], in[1], in[2], in[3]};
        }
        for (unsigned k = 0; k < 4; k++)
            out[k] = ((uint8_t *)&p->steps[i])[k];
        return true;
    case 7:
    case 8: {
        if (i >= (op == 7 ? 8 : PIXELS))
            return false;
        RGB *c = op == 7 ? &p->colors[i] : &p->pixels[i];
        if (write)
            *c = (RGB){in[0], in[1], in[2]};
        out[0] = c->r;
        out[1] = c->g;
        out[2] = c->b;
        return true;
    }
    case 9:
        if (!write || in[0] != 'A' || in[1] != '9' || in[2] != '7' || in[3] != '0' ||
            in[4] != active)
            return false;
        if (i == 1)
            return save_profile(active);
        if (i == 2) {
            if (!reload_profile(active))
                return false;
        } else if (i == 3)
            profile_reset(active);
        else
            return false;
        select_profile(active);
        return true;
    case 10:
        if (write) {
            if (in[0] >= STAGES || !(in[1] & BIT(in[0])) || in[2] > 7)
                return false;
            p->stage = in[0];
            p->mask = in[1];
            p->options = in[2];
            stage_changed = true;
        }
        out[0] = p->stage;
        out[1] = p->mask;
        out[2] = p->options;
        return true;
    default:
        return false;
    }
}

// Feature reports: the original's commands, the layout's own API 2 (first byte 0xa9) and "CPI1". The core
// answers "PCPI".
bool on_feature(const uint8_t b[8], uint8_t reply[8]) {
    if (b[0] == 'P' && b[1] == 'C' && b[2] == 'P' && b[3] == 'I')
        return false;
    original_reset();
    if (b[0] == 'C' && b[1] == 'P' && b[2] == 'I' && b[3] == '1') {
        if (b[4] < 240 && !(b[5] | b[6] | b[7])) {
            current.dpi[current.stage] = (b[4] + 1) * 50;
            stage_changed = true;
            controls_update();
            diag.cpi = cpi;
        }
        return true; // reply[0] = 0: the live diagnostic snapshot
    }
    if (b[0] == 0x06 || b[0] == 0x86) {
        // Shared stock lighting commands, limited to the seven V108 modes.
        reply[0] = b[0];
        if (b[0] == 6 && b[1] > 6) {
            reply[0] = 0xff;
            return true;
        }
        if (!setting(2, 0, b + 1, reply + 1, b[0] == 6))
            reply[0] = 0xff;
        else if (b[0] == 6)
            profile_changed();
        return true;
    }
    if (b[0] != 0xa9) {
        if (!original_feature(b, reply)) {
            reply[0] = 0xff;
            refused(1, b);
        } else if (!(b[0] & 128))
            profile_changed();
        return true;
    }
    reply[0] = 0xa9;
    reply[1] = b[1];
    reply[2] = b[2];
    if (!setting(b[1] & 127, b[2], b + 3, reply + 3, !(b[1] & 128))) {
        reply[1] = 0xff;
        reply[2] = b[1];
    }
    return true;
}
