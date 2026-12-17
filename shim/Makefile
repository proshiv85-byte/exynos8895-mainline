CROSS_COMPILE ?= aarch64-linux-gnu-
CC := $(CROSS_COMPILE)gcc
OBJCOPY := $(CROSS_COMPILE)objcopy

IMAGE ?= ../build/arch/arm64/boot/Image
DTBDIR ?= ../build/arch/arm64/boot/dts/exynos
# KEY:DTB, KEY = the model prefix of S-Boot's androidboot.bootloader. The
# first is also the default (no or unknown S-Boot version).
BOARDS ?= G955:$(DTBDIR)/exynos8895-dream2lte.dtb \
	  G950:$(DTBDIR)/exynos8895-dreamlte.dtb \
	  N950:$(DTBDIR)/exynos8895-greatlte.dtb
# DTB=file: one DTB for every board
ifneq ($(DTB),)
BOARDS := G955:$(DTB)
endif
# Set DEV_RECOVERY=1 to make every reset of the new kernel boot TWRP
DEV_RECOVERY ?= 0
# Set LZ4=1 to carry the Image LZ4-compressed (needs the lz4 tool)
LZ4 ?= 0

ifeq ($(LZ4),1)
PAYLOAD := Image.lz4
CPPFLAGS := -DLZ4_IMAGE
else
PAYLOAD := $(IMAGE)
endif
CPPFLAGS += $(EXTRA_CPPFLAGS) -DIMAGE_PATH='"$(abspath $(PAYLOAD))"' -I.
CFLAGS := -O2 -ffreestanding -fno-builtin -fno-stack-protector -fno-pic \
	-mgeneral-regs-only -mstrict-align -fno-asynchronous-unwind-tables -Wall
# Set UPLOAD=1 to make crashes (panic, watchdog, forced reset) stop in
# S-Boot's upload mode; needs S-Boot's debug level (PARAM DEBUG_LEVEL) at MI or HI
UPLOAD ?= 0
ifeq ($(UPLOAD),1)
CPPFLAGS += -DUPLOAD_ON_CRASH
endif
ifeq ($(DEV_RECOVERY),1)
CPPFLAGS += -DDEV_RECOVERY
endif

shim.bin: shim.elf
	$(OBJCOPY) -O binary $< $@

# each DTB with zero linux,initrd-start/-end for boot.c to fill in, and
# the table dtb_select() searches. shim.S has 4 slots of 256 KiB for them.
dtbs.inc: $(foreach b,$(BOARDS),$(lastword $(subst :, ,$(b)))) FORCE
	rm -f shim-*.dtb
	n=0; for b in $(BOARDS); do \
		key=$${b%%:*}; dtb=$${b#*:}; \
		[ $$n -lt 4 ] || { echo "more than 4 boards" >&2; exit 1; }; \
		[ $${#key} -le 8 ] || { echo "key $$key: over 8 chars" >&2; exit 1; }; \
		cp $$dtb shim-$$n.dtb; \
		fdtput -t x shim-$$n.dtb /chosen linux,initrd-start 0 0; \
		fdtput -t x shim-$$n.dtb /chosen linux,initrd-end 0 0; \
		[ $$(stat -c %s shim-$$n.dtb) -le 262144 ] || \
			{ echo "$$dtb: over 256 KiB" >&2; exit 1; }; \
		echo "$$key $$n"; n=$$((n + 1)); \
	done > dtbs.list
	{ echo '	.section .payload, "a"'; echo '	.balign 8'; \
	  echo '	.globl dtb_table'; echo 'dtb_table:'; \
	  while read key n; do \
		printf '	.ascii "%s"\n	.zero %d\n' "$$key" $$((8 - $${#key})); \
		echo "	.quad dtb_$$n - dtb_table, dtb_$${n}_end - dtb_table"; \
	  done < dtbs.list; \
	  echo '	.quad 0, 0, 0'; \
	  while read key n; do \
		echo '	.balign 16'; echo "dtb_$$n:"; \
		echo "	.incbin \"$(CURDIR)/shim-$$n.dtb\""; \
		echo '	.balign 16'; echo "dtb_$${n}_end:"; \
	  done < dtbs.list; } > $@

Image.lz4: $(IMAGE) FORCE
	lz4 -q -l -9 -f $< $@

shim.elf: shim.S boot.c lz4.c shim.lds dtbs.inc $(PAYLOAD) FORCE
	$(CC) $(CPPFLAGS) $(CFLAGS) -nostdlib -static -Wl,-T,shim.lds \
		-Wl,--build-id=none -o $@ shim.S boot.c lz4.c

clean:
	rm -f shim.elf shim.bin shim-*.dtb dtbs.inc dtbs.list Image.lz4

.PHONY: clean FORCE
