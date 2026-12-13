/* SPDX-License-Identifier: GPL-2.0 */
/*
 * All code and data first, the payload (DTBs + Image) last: the Image is
 * copied/unpacked to IMAGE_DEST over the payload, so anything the shim still
 * needs afterwards (boot.c's strings in .rodata, the stack) must lie below
 * it; dtb_table, at the payload's start, stays below IMAGE_DEST. Without a
 * script, lld puts .rodata after the payload.
 *
 * S-Boot does not run the shim at this address (0x800c0000 on the S8+):
 * the code must stay position independent, see shim.S.
 */
OUTPUT_ARCH(aarch64)
ENTRY(_head)

SECTIONS
{
	. = 0x80080000;
	.text : {
		*(.text .text.*)	/* shim.S first: it holds the header */
		*(.rodata .rodata.*)
		*(.data .data.*)
		*(.bss .bss.* COMMON)
	}
	code_end = .;

	.payload : { *(.payload) }

	/DISCARD/ : { *(.eh_frame*) *(.comment) *(.note*) }
}

/* IMAGE_DEST in shim.S */
ASSERT(code_end <= 0x80200000, "shim code reaches into IMAGE_DEST")
