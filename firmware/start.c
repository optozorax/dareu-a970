#include "board.h"

extern uint32_t _stack, _load, _data, _edata, _bss, _ebss;
_Noreturn void run(void);
volatile uint32_t ticks;

// The loader inspects this SRAM word after SYSRESETREQ. Never use it for .data.
#define BOOT_FLAG REG(0x20000000)
#define IAP_MAGIC 0x55aafaf5u

_Noreturn void return_to_loader(void) {
    __asm volatile("cpsid i" ::: "memory");
    BOOT_FLAG = IAP_MAGIC;
    __asm volatile("dsb" ::: "memory");
    REG(0xe000ed0c) = 0x05fa0004;
    __asm volatile("dsb" ::: "memory");
    for (;;) {
    }
}

// The main loop stamps this on every pass. A command that never returns would otherwise
// leave a persistent image without USB loader entry, so a stall restarts into IAP.
volatile uint32_t heartbeat;
#define STALL_MS 2000u

static void systick(void) {
    ++ticks;
#if TRIAL_MS
    if (ticks >= TRIAL_MS)
        return_to_loader();
#endif
    if (ticks - heartbeat > STALL_MS)
        return_to_loader();
}

uint32_t micros(void) {
    uint32_t t, phase, waiting;
    do {
        t = ticks;
        phase = REG(0xe000e018); // SysTick current value counts down from 47999
        waiting = REG(0xe000ed04) & BIT(26);
    } while (t != ticks);
    if (waiting && phase > 24000)
        ++t; // called from an interrupt that holds back the SysTick handler
    // x / 48 without the division routine: 43691 / 2^21 is exact for every x up to 47999.
    return t * 1000u + ((47999u - phase) * 43691u >> 21);
}

// Independent of the USB stack. Bounded even if the crystal/PLL is absent.
static void wait_for(volatile uint32_t *r, uint32_t mask, uint32_t val) {
    for (unsigned i = 0; i < 200000; ++i)
        if ((*r & mask) == val)
            return;
    return_to_loader();
}

static void clocks(void) {
    CK(0x10c) = BIT(4);               // reset watchdog configuration
    CK(0x24) &= ~(BIT(10) | BIT(11)); // disconnect PLL consumers first
    CK(4) |= BIT(11);                 // Internal 8 MHz oscillator
    wait_for(&CK(8), BIT(3), BIT(3));
    CK(4) = (CK(4) & ~7u) | 3;
    wait_for(&CK(0x34), 7, 3);
    CK(4) &= ~BIT(9);
    delay_us(50);
    CK(0) = BIT(8);      // PLL source HSI, USB /1
    CK(0x18) = 6u << 23; // 48 MHz
    CK(4) |= BIT(9);
    wait_for(&CK(8), BIT(1), BIT(1));
    REG(0x40080200) = (REG(0x40080200) & ~7u) | 2u | BIT(4);
    CK(0x20) = 0;
    CK(4) = (CK(4) & ~7u) | 1;
    wait_for(&CK(0x34), 7, 1);
    CK(0x24) |= BIT(10) | BIT(16) | BIT(17) | BIT(18); // USB, A/B/C
    CK(0x2c) |= BIT(4) | BIT(14);                      // SPI0, AFIO
    CK(0x104) = BIT(5);                                // reset USB peripheral
    CK(0x40) |= BIT(5) | BIT(1) | BIT(0);              // trim HSI on USB SOF
}

_Noreturn void reset(void) {
    __asm volatile("cpsid i" ::: "memory");
    BOOT_FLAG = IAP_MAGIC; // allow a watchdog reset to reach the loader
    REG(0xe000e010) = 0;
    REG(0xe000e180) = 0xffffffff;
    REG(0xe000e280) = 0xffffffff;
    REG(0xe000ed08) = AP_BASE;
    __asm volatile("dsb\n isb" ::: "memory");
    uint32_t *init = &_load;
    for (uint32_t *p = &_data; p < &_edata;)
        *p++ = *init++;
    for (uint32_t *p = &_bss; p < &_ebss;)
        *p++ = 0;
    clocks();
    REG(0xe000e014) = 48000 - 1;
    REG(0xe000e018) = 0;
    REG(0xe000e010) = 7; // core clock, interrupt, enable
    __asm volatile("cpsie i" ::: "memory");
    run();
}

typedef void (*handler)(void);
__attribute__((section(".vectors"), used)) static const handler vectors[48] = {
    [0] = (handler)&_stack,         [1] = reset,
    [2 ... 14] = return_to_loader,  [15] = systick,
    [16 ... 32] = return_to_loader, [33] = lights_irq,
    [34] = wheel_irq,               [35 ... 47] = return_to_loader,
};

// Signed division on top of the unsigned routine. libgcc's fast version costs 460 bytes of flash.
// The run-time ABI wants the quotient in r0 and the remainder in r1.
uint64_t __aeabi_idivmod(int a, int b) {
    unsigned n = a < 0 ? 0u - a : (unsigned)a, d = b < 0 ? 0u - b : (unsigned)b;
    unsigned quotient = n / d, rest = n - quotient * d;
    if ((a ^ b) < 0)
        quotient = 0u - quotient;
    if (a < 0)
        rest = 0u - rest;
    return quotient | (uint64_t)rest << 32;
}

int __aeabi_idiv(int a, int b) {
    return (int)__aeabi_idivmod(a, b);
}

void *memset(void *dst, int ch, __SIZE_TYPE__ len) {
    uint8_t *p = dst;
    while (len--)
        *p++ = ch;
    return dst;
}

void *memcpy(void *dst, const void *src, __SIZE_TYPE__ len) {
    uint8_t *out = dst;
    const uint8_t *in = src;
    while (len--)
        *out++ = *in++;
    return dst;
}
