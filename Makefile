CROSS ?= arm-none-eabi-
CC = $(CROSS)gcc
HOSTCC ?= cc
# make LAYOUT=name builds layouts/name. Its rules.mk turns features on: see layouts/README.md.
# A layout kept elsewhere, in your own repository for example: make LAYOUT_DIR=/path/to/it,
# named after its folder unless LAYOUT is given too.
ifdef LAYOUT_DIR
LAYOUT ?= $(notdir $(abspath $(LAYOUT_DIR)))
else
LAYOUT ?= default
LAYOUT_DIR := layouts/$(LAYOUT)
endif
include $(LAYOUT_DIR)/rules.mk
FEATURES = WHEEL_FILTER WHEEL_SMOOTH WHEEL_LOG
on = $(filter yes,$($(1)_ENABLE))
FLAGS = -mcpu=cortex-m0plus -mthumb -Os -g -std=gnu11 -Wall -Wextra -Werror \
        -ffreestanding -fno-builtin -fdata-sections -ffunction-sections -nostdlib
CORE = firmware/start.c firmware/main.c firmware/board.c firmware/wheel.c firmware/led.c
USB = firmware/usb.c firmware/srom.S
# A layout's C and assembly files; .incbin in its assembly finds files in its folder.
LAYOUT_SRC = $(wildcard $(LAYOUT_DIR)/*.c) $(wildcard $(LAYOUT_DIR)/*.S)
PLAY = $(CORE) firmware/core.c firmware/defaults.c $(LAYOUT_SRC) $(USB)
HEADERS = firmware/board.h firmware/app.h firmware/mouse.h firmware/storage.h firmware/descriptors.h

.PHONY: all test clean
all: build/play.bin build/play-dev.bin

# What differs between the check build and the persistent one, by target name. Not target-specific
# variables: the check build depends on the persistent one, and make would pass them on to it.
TIMEOUT_build/play.elf = 25000
TIMEOUT_build/play-dev.elf = 0
# FILL=0xe800 pads the check build up to that address, see firmware/a970.ld, to prove that the
# loader writes the highest pages. That also wipes V108's settings at 0xb800, so it is off unless asked.
FILL ?=
comma := ,
# The check build names the firmware built with it, by cksum and length; a970 checks the pair.
CHECK_ONLY_build/play.elf = $(if $(FILL),-Wl$(comma)--defsym=trial_fill_to=$(FILL)) \
    -DFIRMWARE_CKSUM=$(word 1,$(shell cksum build/play-dev.bin))u \
    -DFIRMWARE_LENGTH=$(word 2,$(shell cksum build/play-dev.bin))u
build/play.elf: build/play-dev.bin
LAYOUT_FLAGS = -Ifirmware -Wa,-I$(LAYOUT_DIR) \
    -DLAYOUT_NAME='"$(LAYOUT)"' $(if $(PRODUCT),-DPRODUCT='"$(PRODUCT)"') \
    $(if $(MANUFACTURER),-DMANUFACTURER='"$(MANUFACTURER)"') \
    $(if $(filter yes,$(ORIGINAL_REPORTS)),-DORIGINAL_REPORTS) \
    $(foreach f,$(FEATURES),$(if $(call on,$(f)),-DWITH_$(f)))
build/play.elf build/play-dev.elf: $(PLAY) build/layout \
    $(wildcard $(LAYOUT_DIR)/*.h) $(wildcard $(LAYOUT_DIR)/*.bin) $(LAYOUT_DIR)/rules.mk
build/play.elf build/play-dev.elf: $(HEADERS) firmware/a970.ld vendor/sensor-program.bin Makefile
	$(CC) $(FLAGS) $(LAYOUT_FLAGS) $(CHECK_ONLY_$@) -DTRIAL_MS=$(TIMEOUT_$@) -Wl,--gc-sections,-Map=$@.map \
	    -T firmware/a970.ld $(PLAY) -lgcc -o $@
	$(CROSS)size $@

# Every feature on the minimal layout, built for the mouse, so that no feature stops building unseen:
# neither public layout turns all of them on.
EVERY_FEATURE = $(CORE) firmware/core.c firmware/defaults.c layouts/minimal/layout.c $(USB)
build/features.elf: $(EVERY_FEATURE) $(HEADERS) firmware/a970.ld vendor/sensor-program.bin Makefile
	$(CC) $(FLAGS) -Ifirmware -DLAYOUT_NAME='"features"' $(foreach f,$(FEATURES),-DWITH_$(f)) -DTRIAL_MS=0 \
	    -Wl,--gc-sections -T firmware/a970.ld $(EVERY_FEATURE) -lgcc -o $@
	$(CROSS)size $@

# Changes when another layout or other switches are chosen, so that nothing old stays.
STAMP = $(LAYOUT) $(abspath $(LAYOUT_DIR)) FILL=$(FILL) PRODUCT=$(PRODUCT) MANUFACTURER=$(MANUFACTURER) ORIGINAL_REPORTS=$(ORIGINAL_REPORTS) \
    $(foreach f,$(FEATURES),$(f)=$($(f)_ENABLE))
.PHONY: FORCE
build/layout: FORCE
	@mkdir -p build
	@echo "$(STAMP)" | cmp -s - $@ || echo "$(STAMP)" > $@

build/%.bin: build/%.elf
	$(CROSS)objcopy -O binary $< $@

# The check build ends with its own cksum, so that a970 refuses a file that was cut off or damaged.
build/play.bin: build/play.elf
	$(CROSS)objcopy -O binary $< $@.tmp
	sum=$$(cksum < $@.tmp | cut -d' ' -f1); \
	    printf "$$(printf '\\%03o\\%03o\\%03o\\%03o' $$((sum & 255)) $$((sum >> 8 & 255)) $$((sum >> 16 & 255)) $$((sum >> 24)))" >> $@.tmp
	mv $@.tmp $@

# The offline tests run the firmware on the PC, over simulated registers. Undefined behavior stops
# them. They put several files into one, where two file-level variables of one name can silently
# become one variable: -Wredundant-decls finds most of these, and `make test` looks for the rest.
HOST = $(HOSTCC) -std=gnu11 -O2 -Wall -Wextra -Werror -Wredundant-decls \
    -fsanitize=undefined -fno-sanitize-recover -Ifirmware
HOST_SOURCES = tests/fixture.h $(CORE) firmware/core.c firmware/defaults.c $(HEADERS) Makefile
TESTS = core default commands wheel image descriptors descriptors-original

# The core with a plain mouse: the sample loop, USB reports, the loader reset, the wheel decoder, flash.
build/test-core: tests/core.c $(HOST_SOURCES)
	mkdir -p build
	$(HOST) -DMANUFACTURER='"Maker"' $< firmware/defaults.c -o $@

# The default layout on the core, with the layout in the same file as its tests.
build/test-default: tests/default.c $(wildcard layouts/default/*) $(HOST_SOURCES)
	mkdir -p build
	$(HOST) $< firmware/defaults.c -lm -o $@

# The core with every feature and the minimal layout, driven from outside through tests/play.h. A
# layout kept elsewhere can test itself the same way, see docs/development.md.
build/test-commands build/test-wheel: build/test-%: tests/%.c tests/play.c tests/play.h \
    $(wildcard layouts/minimal/*) $(HOST_SOURCES)
	mkdir -p build
	$(HOST) $< tests/play.c firmware/defaults.c $(wildcard layouts/minimal/*.c) -lm -o $@

# The USB descriptors as the default layout has them, and as every other layout has them.
build/test-descriptors-original: DEFINE = -DORIGINAL_REPORTS -DPRODUCT='"USB Gaming Mouse"' -DMANUFACTURER='"HOLTEK"'
build/test-descriptors-original build/test-descriptors: tests/descriptors.c firmware/descriptors.h $(wildcard descriptors/*.bin) Makefile
	mkdir -p build
	$(HOST) $(DEFINE) $< -o $@

build/test-image: tests/image.c Makefile
	mkdir -p build
	$(HOST) $< -o $@

test: all build/features.elf $(TESTS:%=build/test-%)
	cd flasher && cargo test --quiet && cargo build --quiet
	# The Makefile's cksum and a970's agree: the pair passes, a changed firmware or a cut check build does not.
	$(FLASHER_TARGET)/debug/a970 install build/play-dev.bin --check build/play.bin
	cp build/play-dev.bin build/changed.bin && printf '\000\000\000\000' >> build/changed.bin
	$(FLASHER_TARGET)/debug/a970 install build/changed.bin --check build/play.bin 2>&1 | grep -q "made with another firmware"
	head -c 19000 build/play.bin > build/cut.bin
	$(FLASHER_TARGET)/debug/a970 install build/play-dev.bin --check build/cut.bin 2>&1 | grep -q "damaged or cut off"
	./build/test-image build/play.bin build/play-dev.bin
ifeq ($(LAYOUT),default)
	# No two variables of one name in the core and the default layout, which tests/default.c puts into one file.
	! $(CROSS)nm build/play-dev.elf | awk '$$2 ~ /^[bdr]$$/ && $$3 !~ /[.$$]/ {print $$3}' | sort | uniq -d | grep .
endif
	set -e; for t in $(filter-out image,$(TESTS)); do ./build/test-$$t; done

clean:
	$(RM) $(foreach f,play play-dev,build/$(f).elf build/$(f).elf.map build/$(f).bin) build/features.elf $(TESTS:%=build/test-%) build/layout build/changed.bin build/cut.bin

.PHONY: a970
# The flasher for the system that has the mouse: from WSL the mouse stays with Windows, and so does
# the program. build/a970.exe there, build/a970 elsewhere.
a970:
	mkdir -p build
	if command -v cargo.exe > /dev/null; then \
	    cd flasher && cargo.exe build --release --quiet --target-dir target/windows && cp target/windows/release/a970.exe ../build/; \
	else cd flasher && cargo build --release --quiet && cp $(abspath $(FLASHER_TARGET))/release/a970 ../build/; fi

.PHONY: release
# What other owners download: each public layout with its check build, unpadded, and the flasher.
# The folder must not exist yet, so that nothing old ships; the release stops at the first failure.
FLASHER_TARGET = $(or $(CARGO_TARGET_DIR),flasher/target)
RELEASE ?= build/release
release:
	@if [ -e $(RELEASE) ]; then echo "$(RELEASE) exists: move it away or remove it first"; exit 1; fi
	cd flasher && cargo test --release --quiet
	mkdir -p $(RELEASE)
	set -e; for layout in default minimal; do \
	    $(MAKE) --no-print-directory LAYOUT=$$layout LAYOUT_DIR=layouts/$$layout FILL= build/play.bin build/play-dev.bin; \
	    firmware=$$(wc -c < build/play-dev.bin); check=$$(wc -c < build/play.bin); \
	    if [ $$firmware -gt 49152 ] || [ $$check -gt $$((firmware + 256)) ]; then \
	        echo "$$layout: $$firmware bytes, check build $$check: too big, or padded"; exit 1; fi; \
	    cp build/play-dev.bin $(RELEASE)/$$layout.bin; cp build/play.bin $(RELEASE)/$$layout-check.bin; \
	done
	cd flasher && cargo build --release
	cp $(FLASHER_TARGET)/release/a970 $(RELEASE)/a970-linux
	# From WSL, Windows' own cargo builds the Windows program; elsewhere build it on Windows.
	if command -v cargo.exe > /dev/null; then \
	    cd flasher && cargo.exe build --release --target-dir target/windows && cp target/windows/release/a970.exe $(abspath $(RELEASE))/; \
	else echo "No cargo.exe here: build a970.exe on Windows"; fi
	cp flasher/70-a970.rules LICENSE $(RELEASE)/
	# Every firmware holds the sensor's program, which is not under that license.
	cp vendor/README.md $(RELEASE)/SENSOR-PROGRAM.md
	$(MAKE) --no-print-directory build/play.bin build/play-dev.bin
	ls -l $(RELEASE)
