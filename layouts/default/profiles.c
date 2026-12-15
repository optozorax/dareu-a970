// Six profiles in the layout's eight flash pages. The previous good copy of each profile stays
// until its replacement is complete.
#include "default.h"

enum { MAGIC = 0x32423941 };
typedef struct {
    uint32_t magic, seq, slot, check;
    Profile profile;
} ProfileRecord;
_Static_assert(sizeof(ProfileRecord) <= LAYOUT_PAGE_BYTES && sizeof(ProfileRecord) % 4 == 0, "record layout");
Profile profiles[PROFILES];
uint8_t active;
static uint8_t unsaved; // a bit for each profile that DAREU's program changed since it was saved

void profile_reset(unsigned slot) {
    static const Profile defaults = {
        .rate = 1,
        .x = 100,
        .y = 100,
        .debounce = 2,
        .mask = 31,
        .wheel = 1,
        .light = {RAINBOW, 0, 50, 5, 1},
        .colors = {{255, 0, 0},
                   {0, 0, 255},
                   {0, 255, 0},
                   {255, 255, 0},
                   {0, 255, 255},
                   {255, 127, 0},
                   {255, 0, 255},
                   {255, 255, 255}},
        .indicator = {{255, 0, 0},
                      {0, 0, 255},
                      {0, 255, 0},
                      {255, 255, 0},
                      {255, 0, 255},
                      {0, 255, 255},
                      {255, 127, 0},
                      {255, 255, 255}},
        .dpi = {800, 1200, 2400, 4000, 18000, 8000, 250, 250},
        .map = {{MOUSE, 1},
                {MOUSE, 2},
                {MOUSE, 3},
                {MOUSE, 5},
                {MOUSE, 4},
                {DPI_NEXT},
                {DPI_DOWN},
                {LIGHT_NEXT},
                {SCROLL, 1},
                {SCROLL, 255}},
    };
    profiles[slot] = defaults;
    unsaved &= ~BIT(slot);
}

bool profile_valid(const Profile *p) {
    if ((p->rate != 1 && p->rate != 2 && p->rate != 4 && p->rate != 8) || p->x > 200 ||
        p->y > 200 || !p->debounce || p->debounce > 30 || p->stage >= STAGES ||
        !(p->mask & BIT(p->stage)) || p->wheel < 1 || p->wheel > 10 || p->light.effect > DIRECT ||
        p->light.palette >= 8 || p->light.brightness > 50 || !p->light.speed ||
        p->light.speed > 10 || p->light.reverse > 1)
        return false;
    for (unsigned i = 0; i < STAGES; i++)
        if (!p->dpi[i] || p->dpi[i] > 18000 || p->dpi[i] % 50)
            return false;
    for (unsigned i = 0; i < INPUTS; i++)
        if (!action_valid(p->map[i]))
            return false;
    for (unsigned i = 0; i < STEPS; i++) {
        Step s = p->steps[i];
        if (s.ms && (s.kind > SYSTEM || !action_valid((Action){s.kind, s.a, s.b, 0})))
            return false;
    }
    return true;
}

#define RECORD(i) ((const ProfileRecord *)(const void *)layout_page(i))
enum { RECORD_PAGES = LAYOUT_PAGES };

static uint32_t checksum(const ProfileRecord *r) {
    const uint8_t *data = (const uint8_t *)&r->profile;
    uint32_t hash = 2166136261u ^ r->seq;
    hash = (hash ^ r->slot) * 16777619u;
    for (unsigned i = 0; i < sizeof(Profile); i++)
        hash = (hash ^ data[i]) * 16777619u;
    return hash;
}

static bool valid(const ProfileRecord *r) {
    return r->magic == MAGIC && r->slot < PROFILES && r->seq && r->check == checksum(r) &&
           profile_valid(&r->profile);
}

static int latest[PROFILES];
static uint32_t sequence;
static void scan(void) {
    sequence = 0;
    for (unsigned i = 0; i < PROFILES; i++)
        latest[i] = -1;
    for (unsigned i = 0; i < RECORD_PAGES; i++) {
        const ProfileRecord *r = RECORD(i);
        if (!valid(r))
            continue;
        int old = latest[r->slot];
        if (old < 0 || r->seq > RECORD(old)->seq)
            latest[r->slot] = i;
        if (r->seq > sequence)
            sequence = r->seq;
    }
}

bool reload_profile(unsigned slot) {
    if (slot >= PROFILES || latest[slot] < 0)
        return false;
    const ProfileRecord *r = RECORD(latest[slot]);
    if (!valid(r))
        return false;
    profiles[slot] = r->profile;
    return true;
}

void profiles_init(void) {
    scan();
    active = 0;
    for (unsigned i = 0; i < PROFILES; i++) {
        if (!reload_profile(i))
            profile_reset(i);
        else if (RECORD(latest[i])->seq == sequence)
            active = i;
    }
}

// Writing a page stops the main loop for some milliseconds, so this runs on a request from the PC or
// while the mouse rests, never because of a button: buttons would wear the flash out.
bool save_profile(unsigned slot) {
    if (slot >= PROFILES || !profile_valid(&profiles[slot]) || sequence == 0xffffffffu)
        return false;
    unsigned target = RECORD_PAGES;
    for (unsigned i = 0; i < RECORD_PAGES; i++) {
        unsigned j = 0;
        while (j < PROFILES && latest[j] != (int)i)
            ++j;
        if (j < PROFILES)
            continue;
        if (target == RECORD_PAGES || RECORD(i)->magic != MAGIC || RECORD(i)->seq < RECORD(target)->seq)
            target = i;
    }
    if (target == RECORD_PAGES)
        return false;
    ProfileRecord r = {MAGIC, sequence + 1, slot, 0, profiles[slot]};
    r.check = checksum(&r);
    bool ok = layout_page_write(target, (const uint32_t *)(const void *)&r, sizeof r / 4);
    scan();
    unsaved &= ~BIT(slot);
    return ok && latest[slot] == (int)target && sequence == r.seq;
}

static bool in_flash(unsigned slot) {
    if (latest[slot] < 0)
        return false;
    const uint8_t *kept = (const uint8_t *)&RECORD(latest[slot])->profile, *now = (const uint8_t *)&profiles[slot];
    for (unsigned i = 0; i < sizeof(Profile); i++)
        if (kept[i] != now[i])
            return false;
    return true;
}

// DAREU's program has no save command, the original keeps what it sends. So do we, once nothing has
// come for SAVE_AFTER ms and the mouse has rested for RESTING ms.
enum { SAVE_AFTER = 3000, RESTING = 200 };
static uint32_t changed_at, moved_at;

void profile_changed(void) {
    unsaved |= BIT(active);
    changed_at = ticks;
}

void profiles_tick(bool resting) {
    if (!resting)
        moved_at = ticks;
    if (!unsaved || ticks - changed_at < SAVE_AFTER || ticks - moved_at < RESTING)
        return;
    // One per tick, and the active one last: the mouse starts with the profile that was saved last.
    unsigned slot = active;
    for (unsigned i = 0; i < PROFILES; i++)
        if (i != active && (unsaved & BIT(i)))
            slot = i;
    if (slot != active)
        unsaved |= BIT(active);
    unsaved &= ~BIT(slot); // also if it cannot be saved: no second try every tick
    if (!in_flash(slot) || (slot == active && RECORD(latest[slot])->seq != sequence))
        save_profile(slot);
}
