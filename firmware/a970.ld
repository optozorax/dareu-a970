ENTRY(reset)
/* The program ends before 0xea00. The layout's eight pages follow at 0xea00-0xf9ff, then the core's
   settings at 0xfa00-0xfdff, just below the option bytes. storage.h checks the same map. See
   docs/loader.md. */
MEMORY {
    AP  (rx)  : ORIGIN = 0x2a00, LENGTH = 0xc000
    RAM (rwx) : ORIGIN = 0x20000008, LENGTH = 0x1ff8
}
_stack = ORIGIN(RAM) + LENGTH(RAM) - 8;
SECTIONS {
    .vectors : { KEEP(*(.vectors)) } > AP
    /* The timed check build fills up to trial_fill_to, so that reading it back proves that the
       loader programs the highest pages. */
    .text : {
        *(.text*) *(.rodata*)
        /* Inside a section . counts from its start, which is 0x2a00 + the 0xc0 vector bytes. */
        . = DEFINED(trial_fill_to) ? MAX(., trial_fill_to - 0x2ac0) : .;
        . = ALIGN(4);
    } > AP
    .data : {
        _data = .;
        *(.data*)
        . = ALIGN(4);
        _edata = .;
    } > RAM AT> AP
    _load = LOADADDR(.data);
    .bss (NOLOAD) : {
        _bss = .;
        *(.bss*) *(COMMON)
        . = ALIGN(4);
        _ebss = .;
    } > RAM
    ASSERT(SIZEOF(.vectors) == 0xc0, "invalid vector table")
    ASSERT(_stack - _ebss >= 1024, "less than 1 KiB stack")
    /DISCARD/ : { *(.ARM.exidx*) *(.ARM.extab*) }
}
