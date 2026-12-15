// The original firmware's settings commands, as DAREU's program sends them: 8-byte feature reports,
// and 64-byte packets for the button table, the colors and macros. Converts only bindings with a
// known equivalent; docs/default.md lists them. Everything is also available through API 2 in
// buttons.c.
#include "default.h"

static uint8_t pending_read, pending_write;
static uint32_t requested;
static uint8_t high_dpi[PROFILES];
// A macro from DAREU's program: command 5 names the button and the number of 64-byte parts.
enum { MACRO_PARTS = 3 };
static uint8_t macro_data[MACRO_PARTS * 64], macro_slot, macro_parts, macro_got;

static unsigned native_index(unsigned i) {
    // V108 puts the chord before the eighth physical input and wheel last.
    static const uint8_t index[16] = {0, 1, 2, 3, 4, 5, 6, 10, 7, 11, 12, 13, 14, 15, 8, 9};
    return index[i];
}

static uint32_t encode(Action a, unsigned slot) {
    switch (a.kind) {
    case MACRO:
        return a.c ? 0x0a000000u | (uint32_t)a.c << 8 | slot : 0;
    case MOUSE:
        return 0x02000000u | (0xefu + a.a) << 8;
    case KEY: {
        uint32_t binding = 0x01000000u | a.a;
        unsigned shift = a.a ? 8 : 0;
        if (a.c) {
            binding |= (uint32_t)a.c << shift;
            shift += 8;
        }
        for (unsigned i = 0; i < 8; i++)
            if (a.b & BIT(i)) {
                if (shift == 24)
                    return 0;
                binding |= (224u + i) << shift;
                shift += 8;
            }
        return binding;
    }
    case SYSTEM:
        return 0x03000000u | ((uint32_t)a.a << 8);
    case MEDIA:
        return 0x04000000u | ((uint32_t)a.a << 8) | a.b;
    case SCROLL:
        return 0x05000000u | (a.a & 128 ? 2u : 1u) << 16 | ((a.a & 128 ? 256u - a.a : a.a) << 8);
    case PAN:
        return 0x05000000u | (a.a & 128 ? 3u : 4u) << 16 | ((a.a & 128 ? 256u - a.a : a.a) << 8);
    case RATE_NEXT:
        return 0x06030000;
    case DPI_UP:
        return 0x08010000;
    case DPI_DOWN:
        return 0x08020000;
    case DPI_NEXT:
        return 0x08030000;
    case DPI_SET:
        return 0x08040000u | ((uint32_t)a.a << 8);
    case PROFILE_NEXT:
        return 0x09000000;
    case LIGHT_NEXT:
        return 0x0b040000;
    case SHIFT:
        return 0x0c040000;
    default:
        break;
    }
    return 0;
}

static bool decode(const uint8_t *v, Action *a) {
    uint8_t x = v[0], y = v[1], z = v[2];
    *a = (Action){0};
    switch (v[3]) {
    case 0:
        break;
    case 1: {
        uint8_t key = 0, mods = 0, other = 0;
        for (int i = 0; i < 3; i++) {
            if (!v[i])
                continue;
            if (v[i] >= 224 && v[i] <= 231)
                mods |= BIT(v[i] - 224);
            else if (!key)
                key = v[i];
            else if (!other)
                other = v[i];
            else
                return false;
        }
        *a = (Action){KEY, key, mods, other};
        break;
    }
    case 2:
        if (y < 240 || y > 244)
            return false;
        *a = (Action){MOUSE, y - 239, 0, 0};
        break;
    case 3:
        *a = (Action){SYSTEM, y, 0, 0};
        break;
    case 4:
        *a = (Action){MEDIA, y, x, 0};
        break;
    case 5:
        if (z < 1 || z > 4 || y > 127)
            return false;
        *a = (Action){z < 3 ? SCROLL : PAN, (z == 2 || z == 3) ? -y : y, 0, 0};
        break;
    case 6:
        if (z != 3)
            return false;
        a->kind = RATE_NEXT;
        break;
    case 8:
        if (z < 1 || z > 4)
            return false;
        a->kind = z == 1 ? DPI_UP : z == 2 ? DPI_DOWN : z == 3 ? DPI_NEXT : DPI_SET;
        if (z == 4)
            a->a = y;
        break;
    case 9:
        a->kind = PROFILE_NEXT;
        break;
    case 10: // DAREU's macro: v[0] the button, v[1] the mode plus one. The steps come with command 5.
        if (y < 1 || y > 3 || z)
            return false;
        *a = (Action){MACRO, STEPS, y == 1 ? 1 : 0, y};
        break;
    case 11:
        a->kind = LIGHT_NEXT;
        break;
    case 12:
        if (z == 4)
            a->kind = SHIFT;
        else if (z != 3)
            return false;
        break;
    default:
        return false;
    }
    return action_valid(*a);
}

// A table the PC asked for goes out as soon as the vendor interface is free, within 500 ms.
void original_tick(void) {
    if (!pending_read || ticks - requested > 500) {
        pending_read = 0;
        return;
    }
    uint8_t data[64];
    for (unsigned j = 0; j < 64; j++)
        data[j] = 0;
    uint8_t op = pending_read;
    if (op == 3) {
        for (unsigned i = 0; i < 16; i++) {
            uint32_t word = encode(current.map[native_index(i)], i);
            for (unsigned j = 0; j < 4; j++)
                data[i * 4 + j] = word >> (j * 8);
        }
    } else {
        RGB *source = op == 10 ? current.indicator : current.colors;
        for (unsigned i = 0; i < 24; i++)
            data[i] = ((uint8_t *)source)[i];
    }
    if (send_packet(data))
        pending_read = 0;
}

// Steps after `from` until the end of that run, without its terminating zero step.
static unsigned run_length(unsigned from) {
    unsigned n = 0;
    while (from + n < STEPS && current.steps[from + n].ms)
        ++n;
    return n;
}

// Moves the runs of steps that macros use to the front, in their order, and clears the rest.
// Returns the first free step.
static unsigned compact_steps(void) {
    uint8_t old[INPUTS];
    for (unsigned i = 0; i < INPUTS; i++)
        old[i] = current.map[i].kind == MACRO ? current.map[i].a : STEPS;
    unsigned to = 0, last = 0;
    unsigned run_from = 0, run_to = 0, run_end = 0; // the run just moved: where it was and is
    bool first = true;
    for (;;) {
        unsigned best = STEPS;
        for (unsigned i = 0; i < INPUTS; i++)
            if (old[i] < best && (first || old[i] > last))
                best = old[i];
        if (best == STEPS)
            break;
        unsigned at;
        if (!first && best < run_end)
            at = run_to + (best - run_from); // a macro that starts inside that run
        else {
            unsigned len = run_length(best) + (best + run_length(best) < STEPS);
            for (unsigned k = 0; k < len; k++)
                current.steps[to + k] = current.steps[best + k];
            at = to;
            run_from = best;
            run_to = to;
            run_end = best + len;
            to += len;
        }
        for (unsigned i = 0; i < INPUTS; i++)
            if (old[i] == best)
                current.map[i].a = at;
        first = false;
        last = best;
    }
    for (unsigned k = to; k < STEPS; k++)
        current.steps[k] = (Step){0};
    return to;
}

// What a step outputs while some keys and buttons are down: the newest key with the modifiers, or
// a mouse button when that was the newest.
typedef struct {
    uint8_t keys[6], count, mods, buttons;
    bool mouse_last;
} Held;
static Step held_step(const Held *h, uint8_t ms) {
    if (h->buttons && (h->mouse_last || !(h->count || h->mods))) {
        unsigned b = 0;
        while (!(h->buttons & BIT(b)))
            ++b;
        return (Step){MOUSE, b + 1, 0, ms};
    }
    if (h->count || h->mods)
        return (Step){KEY, h->count ? h->keys[h->count - 1] : 0, h->mods, ms};
    return (Step){DISABLED, 0, 0, ms};
}

// DAREU's macro: a repeat count (2 bytes, high first), then one pair per event: a byte with bit 7
// for a release and the delay before the event in ms (0x7f: two more bytes hold it), and the key
// (USB usage) or mouse button (0xf0-0xf4). Two zero bytes end it. Each event becomes a step that
// holds what was down before it for its delay. -1 if the steps do not fit in `room`.
static int macro_steps(const uint8_t *d, unsigned size, Step *out, unsigned room, uint16_t *count) {
    *count = (uint16_t)(d[0] << 8 | d[1]);
    Held h = {0};
    unsigned n = 0;
    bool any = false;
    for (unsigned i = 2; i + 1 < size;) {
        uint8_t flag = d[i], code = d[i + 1];
        if (!flag && !code)
            break;
        i += 2;
        unsigned wait = flag & 0x7f;
        if (wait == 0x7f) {
            if (i + 1 >= size)
                return -1;
            wait = (unsigned)d[i] << 8 | d[i + 1];
            i += 2;
        }
        if (any) // hold the state from before this event
            do {
                unsigned part = wait > 255 ? 255 : wait ? wait : 1;
                if (n >= room)
                    return -1;
                out[n++] = held_step(&h, part);
                wait -= wait > part ? part : wait;
            } while (wait);
        any = true;
        bool up = flag & 0x80;
        if (code >= 0xf0 && code <= 0xf4) {
            h.buttons = up ? h.buttons & ~BIT(code - 0xf0) : h.buttons | BIT(code - 0xf0);
            h.mouse_last = true;
        } else if (code >= 0xe0 && code <= 0xe7) {
            h.mods = up ? h.mods & ~BIT(code - 0xe0) : h.mods | BIT(code - 0xe0);
            h.mouse_last = false;
        } else if (code && code < 0xe0) {
            unsigned k = 0;
            while (k < h.count && h.keys[k] != code)
                ++k;
            if (k < h.count) { // already down: release it, or press again as the newest
                for (; k + 1 < h.count; k++)
                    h.keys[k] = h.keys[k + 1];
                --h.count;
            }
            if (!up) {
                if (h.count == 6) {
                    for (k = 0; k + 1 < 6; k++)
                        h.keys[k] = h.keys[k + 1];
                    --h.count;
                }
                h.keys[h.count++] = code;
            }
            h.mouse_last = false;
        }
    }
    if (any) { // what the last event left down, briefly, so that repeats are separate presses
        if (n >= room)
            return -1;
        out[n++] = held_step(&h, 1);
    }
    return (int)n;
}

// The steps of DAREU's macro for one button, in place of that button's previous ones. Only for a
// button that the table made a macro, so that a stray macro never takes a button over. One that does
// not fit changes nothing.
static bool macro_store(unsigned input, const uint8_t *data, unsigned size) {
    Action *entry = &current.map[input];
    if (entry->kind != MACRO || !entry->c)
        return false;
    Profile before = current;
    entry->a = STEPS;
    unsigned from = compact_steps();
    uint16_t count;
    int n = macro_steps(data, size, current.steps + from, from < STEPS ? STEPS - 1 - from : 0, &count);
    if (n < 0) {
        current = before;
        return false;
    }
    if (n) // an empty macro takes no step: with the storage full, `from` is already past its end
        current.steps[from + n] = (Step){0};
    entry->a = n ? from : STEPS;
    if (entry->c == 1)
        entry->b = count > 255 ? 255 : count ? count : 1;
    return true;
}

// The table that the last feature command announced. Anything else goes to the core.
bool original_packet(const uint8_t data[64]) {
    uint8_t op = pending_write;
    pending_write = 0;
    if (!op || ticks - requested > 500)
        return false;
    if (op == 3) {
        // An entry without an equivalent keeps the button's binding; the others are taken.
        for (unsigned i = 0; i < 16; i++) {
            Action *slot = &current.map[native_index(i)], next;
            if (!decode(&data[i * 4], &next)) {
                refused(3, (const uint8_t[8]){i, data[i * 4], data[i * 4 + 1], data[i * 4 + 2], data[i * 4 + 3]});
                continue;
            }
            if (next.kind == MACRO && slot->kind == MACRO && slot->c) {
                next.a = slot->a; // its steps stay
                if (next.c == 1 && slot->c == 1)
                    next.b = slot->b; // the repeat count came with the macro
            }
            *slot = next;
        }
        select_profile(active);
    } else if (op == 5) {
        for (unsigned j = 0; j < 64; j++)
            macro_data[macro_got * 64 + j] = data[j];
        if (++macro_got < macro_parts) {
            pending_write = 5;
            requested = ticks;
            return true;
        }
        if (!macro_store(native_index(macro_slot), macro_data, macro_parts * 64u))
            refused(4, (const uint8_t[8]){5, macro_slot, macro_parts});
    } else {
        RGB *dest = op == 10 ? current.indicator : current.colors;
        for (unsigned i = 0; i < 24; i++)
            ((uint8_t *)dest)[i] = data[i];
    }
    profile_changed();
    return true;
}

void original_reset(void) {
    pending_write = pending_read = 0;
}

// The last 16 requests that nothing here understood, to learn what DAREU's program also sends.
enum { REFUSED = 16 };
static uint8_t refused_log[REFUSED][9], refused_next, refused_count;

void refused(uint8_t kind, const uint8_t *request) {
    refused_log[refused_next][0] = kind;
    for (unsigned i = 0; i < 8; ++i)
        refused_log[refused_next][1 + i] = request[i];
    refused_next = (refused_next + 1) % REFUSED;
    if (refused_count < REFUSED)
        ++refused_count;
}

// "PLY" 0x40: the refused requests, oldest first, from byte 4 on as many as fit: byte 5 says how
// many there are, then entries of 9 bytes from byte 8. Byte 4 of the request skips that many.
static void send_refused(uint8_t skip) {
    uint8_t r[64] = {'P', 'L', 'Y', 0x40, skip, refused_count};
    for (unsigned k = 0; k < 6 && skip + k < refused_count; ++k) {
        unsigned at = (refused_next + REFUSED - refused_count + skip + k) % REFUSED;
        for (unsigned i = 0; i < 9; ++i)
            r[8 + 9 * k + i] = refused_log[at][i];
    }
    send_packet(r);
}

bool on_packet(uint8_t data[64]) {
    if (original_packet(data))
        return true;
    bool ours = data[0] == 'P' && data[1] == 'L' && data[2] == 'Y';
    if (ours && data[3] == 0x40) {
        send_refused(data[4]);
        return true;
    }
    if (!ours)
        refused(2, data);
    return false;
}

// 0x06/86 is handled in buttons.c, which also has every write saved, see profile_changed().
// Unknown control messages never reset or rewrite a profile.
bool original_feature(const uint8_t b[8], uint8_t reply[8]) {
    unsigned op = b[0] & 127;
    bool write = !(b[0] & 128);
    Profile *p = &current;
    reply[0] = b[0];
    switch (op) {
    case 1:
        if (write) {
            if (b[1] != 1 && b[1] != 2 && b[1] != 4 && b[1] != 8)
                return false;
            p->rate = b[1];
        }
        reply[1] = p->rate;
        reply[4] = 15;
        break;
    case 3:
    case 10:
    case 12:
        if (write) {
            if (b[3] != 1)
                return false;
            pending_write = op;
        } else
            pending_read = op;
        requested = ticks;
        if (!write)
            original_tick(); // usually right away
        reply[3] = 1;
        break;
    case 5: // DAREU's macro for button b[2], in b[3] packets of 64 bytes that follow
        if (!write || b[2] >= 16 || !b[3] || b[3] > MACRO_PARTS)
            return false;
        pending_write = 5;
        macro_slot = b[2];
        macro_parts = b[3];
        macro_got = 0;
        requested = ticks;
        reply[1] = b[1];
        reply[2] = b[2];
        reply[3] = b[3];
        break;
    case 7:
    case 8: {
        unsigned start = op == 7 ? 0 : 4;
        unsigned base = op == 7 ? 3 : 1;
        if (write) {
            if (op == 7 && (b[1] >= STAGES || !(b[2] & BIT(b[1]))))
                return false;
            uint8_t bits = op == 8 ? b[5] : high_dpi[active];
            uint16_t dpi[4];
            for (unsigned i = 0; i < 4; i++) {
                dpi[i] = (b[base + i] + 1) * ((bits & BIT(start + i)) ? 100 : 50);
                if (dpi[i] > 18000)
                    return false;
            }
            if (op == 7) {
                p->stage = b[1];
                p->mask = b[2];
            } else
                high_dpi[active] = bits;
            for (unsigned i = 0; i < 4; i++)
                p->dpi[start + i] = dpi[i];
            select_profile(active);
        }
        if (op == 7) {
            reply[1] = p->stage;
            reply[2] = p->mask;
        }
        // In the units it was written in: 100 per step where the high bit is set or 50 would not fit.
        uint8_t high = high_dpi[active];
        for (unsigned i = 0; i < STAGES; i++)
            if (p->dpi[i] > 256 * 50)
                high |= BIT(i);
        for (unsigned i = 0; i < 4; i++)
            reply[base + i] = p->dpi[start + i] / (high & BIT(start + i) ? 100 : 50) - 1;
        if (op == 8)
            reply[5] = high;
        break;
    }
    case 9:
        if (write) {
            if (b[1] >= PROFILES)
                return false;
            select_profile(b[1]);
        }
        reply[1] = active;
        break;
    case 11:
        if (write) {
            if (b[1] > 200 || b[2] > 200)
                return false;
            p->x = b[1];
            p->y = b[2];
        }
        reply[1] = p->x;
        reply[2] = p->y;
        break;
    default:
        return false;
    }
    return true;
}
