// Flash pages for settings: pages 0-7 at 0xea00 belong to the layout, pages 8 and 9 at 0xfa00 hold
// the core's settings, just below the option bytes at 0xfe00.
#pragma once
#include "board.h"

enum { STORE_BASE = 0xea00, PAGE_BYTES = 512, PAGES = 10 };
// The flash ends at 0x10000 and the option bytes start at 0xfe00: a page past them faults at start.
_Static_assert(STORE_BASE + PAGES * PAGE_BYTES == 0xfe00, "the pages must end at the option bytes");

#ifdef HOST_TEST
static uint32_t pages[PAGES][PAGE_BYTES / 4];

static int stop_after = -1;
static bool flash_word(unsigned page, unsigned offset, uint32_t value, bool erase) {
    if (page >= PAGES || offset >= PAGE_BYTES || offset % 4 || (erase && offset))
        return false;
    if (stop_after == 0)
        return false;
    if (stop_after > 0)
        --stop_after;
    if (erase)
        for (unsigned j = 0; j < PAGE_BYTES / 4; j++)
            pages[page][j] = ~0u;
    else
        pages[page][offset / 4] &= value;
    return true;
}
#else

#define FMC(off) REG(0x40080000u + (off))
static bool flash_word(unsigned page, unsigned offset, uint32_t value, bool erase) {
    if (page >= PAGES || offset >= PAGE_BYTES || offset % 4 || (erase && offset))
        return false;
    const uint32_t address = STORE_BASE + page * PAGE_BYTES + offset;
    FMC(0) = address;
    if (!erase)
        FMC(4) = value;
    FMC(12) = erase ? 8 : 4;
    FMC(20) |= BIT(1);
    FMC(16) = 0x14;
    for (unsigned i = 0; i < 0xfffff; i++) {
        if ((FMC(16) & 12) == 12) {
            uint32_t flags = FMC(24);
            FMC(24) = flags & ~BIT(1);
            return !(flags & (BIT(1) | BIT(17))) && REG(address) == (erase ? ~0u : value);
        }
    }
    return false;
}
#endif

static inline const uint32_t *page_base(unsigned page) {
#ifdef HOST_TEST
    return pages[page];
#else
    return (const uint32_t *)(uintptr_t)(STORE_BASE + page * PAGE_BYTES);
#endif
}

static inline const uint32_t *storage_page(unsigned page) {
    return page < PAGES ? page_base(page) : 0;
}

// Explicit save from RAM only. Erases the whole page, programs the first word last.
// Keep a second copy if an interrupted write must be recoverable. Never save per tick.
static inline bool storage_replace(unsigned page, const uint32_t *ram, unsigned words) {
    if (page >= PAGES || !ram || !words || words > PAGE_BYTES / 4)
        return false;
#ifndef HOST_TEST
    if ((uintptr_t)ram < 0x20000008 || (uintptr_t)ram > 0x20002000 - 4 * words ||
        (uintptr_t)ram % 4)
        return false;
#endif
    lights_pause();
    bool ok = flash_word(page, 0, 0, true);
    for (unsigned i = 1; ok && i <= words; ++i) {
        unsigned index = i == words ? 0 : i;
        if (ram[index] != UINT32_MAX)
            ok = flash_word(page, index * 4, ram[index], false);
    }
    lights_resume();
    return ok;
}
