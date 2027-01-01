/*
 * The Sega mapper with pages in the flash: core 1's loop, by hand.
 *
 * One uncached flash read takes about 260 ns. A data read on the SC-3000
 * gives about 560 ns from MREQ to data, so pages in the flash are served on
 * demand; but an opcode fetch gives only about 350 ns with no wait states
 * (the ColecoVision adds one to every M1), so code must run from the pages
 * in RAM. Core 1's interpolators do the address arithmetic (set up by
 * serve_mapper_flash in sega_cart.c):
 *
 *   interp0, written with the GPIO sample:
 *     PEEK0 = &sf_ctx.slot[(a >> 14) & 3]
 *     PEEK1 = a & 0x3FFF                      (offset in a RAM page)
 *   interp1, written with the GPIO sample or an address:
 *     PEEK0 = ((a >> 9) & 31) * 4 - 1         (chunk table entry, from an odd slot value)
 *     PEEK1 = a & 0x1FC                       (word in the 512-byte chunk)
 *
 * sf_ctx.slot[n] is a RAM page (16k aligned), a flash page's chunk table + 1,
 * or for slot 3 ($C000-$FFFF) the cart's RAM + 2.
 *
 * Registers, for good:
 *   r7  SIO                      r8  word index (a >> 2) held in r9
 *   r6  interp0 (interp1 +40)    r9  that word
 *   r5  0x00FF0000 (data pins)
 * GPIO28 (~DSRAM) is held high by an output override, so GPIO_OUT can be
 * written whole.
 */
	.syntax unified
	.cpu cortex-m0plus
	.thumb

	.equ SIO_IN,      0x04
	.equ SIO_OUT,     0x10
	.equ SIO_OE_SET,  0x24
	.equ SIO_OE_CLR,  0x28
	.equ I0_ACCUM0,   0x00
	.equ I0_PEEK0,    0x20
	.equ I0_PEEK1,    0x24
	.equ I1_ACCUM0,   0x40
	.equ I1_PEEK0,    0x60
	.equ I1_PEEK1,    0x64
	.equ CTX_MASK,    16
	.equ CTX_PAGES,   20

/* name: the function. section: where it goes. ram, bits: the address and size of what is at $C000. sms: see to the ports too */
	.macro	SERVE_FLASH name, section, ram, bits, sms
	.section \section\().\name, "ax", %progbits
	.global \name
	.type \name, %function
	.thumb_func
\name:
	cpsid	i
	ldr	r7, =0xD0000000
	ldr	r6, =0xD0000080
	ldr	r5, =0x00FF0000
	movs	r4, #0
	mvns	r4, r4
	mov	r8, r4		

wait\@:
	ldr	r1, [r7, #SIO_IN]
	lsls	r2, r1, #5		@ MREQ
	.if \sms
	bpl	active\@
	lsls	r2, r1, #2		@ IOR
	bmi	wait\@
	mov	r0, r1
	bl	sms_port_asm
	b	wait\@
	.else
	bmi	wait\@
	.endif

active\@:
	lsls	r2, r1, #7		@ MEMR
	bmi	notread\@
	str	r1, [r6, #I0_ACCUM0]
	ldr	r0, [r6, #I0_PEEK0]
	ldr	r0, [r0]
	lsls	r3, r0, #31		@ N: flash page, C: cart RAM
	bmi	flash\@
	bcs	cartram\@
	ldr	r2, [r6, #I0_PEEK1]
	ldrb	r2, [r0, r2]
drive\@:
	lsls	r2, r2, #16
	str	r2, [r7, #SIO_OUT]
	str	r5, [r7, #SIO_OE_SET]
1:	ldr	r0, [r7, #SIO_IN]
	lsls	r2, r0, #5		@ MREQ up: done
	bmi	2f
	lsls	r2, r0, #7		@ MEMR still down: wait
	bpl	1b
2:	str	r5, [r7, #SIO_OE_CLR]
	b	wait\@

cartram\@:
	subs	r0, #2
	lsls	r2, r1, #(32 - \bits)
	lsrs	r2, r2, #(32 - \bits)
	ldrb	r2, [r0, r2]
	b	drive\@

flash\@:					@ r0 = chunk table + 1, r1 = pins
	uxth	r2, r1
	lsrs	r2, r2, #2
	cmp	r2, r8
	beq	held\@
	str	r1, [r6, #I1_ACCUM0]
	ldr	r3, [r6, #I1_PEEK0]
	ldr	r3, [r0, r3]
	ldr	r0, [r6, #I1_PEEK1]
	ldr	r3, [r3, r0]
	mov	r8, r2
	mov	r9, r3
held\@:
	mov	r3, r9
	lsls	r0, r1, #30
	lsrs	r0, r0, #27		@ (a & 3) * 8
	lsrs	r3, r0
	lsls	r2, r3, #24
	lsrs	r2, r2, #24
	b	drive\@

notread\@:				@ MREQ down, MEMR up: a write, or a refresh
	lsls	r2, r1, #6		@ MEMW
	bmi	wait\@
	uxth	r0, r1
	lsrs	r2, r0, #14
	cmp	r2, #3
	bne	3f
	ldr	r2, [r7, #SIO_IN]
	lsls	r2, r2, #8
	lsrs	r2, r2, #24
	ldr	r3, =\ram
	lsls	r1, r0, #(32 - \bits)
	lsrs	r1, r1, #(32 - \bits)
	strb	r2, [r3, r1]
	ldr	r3, =0xFFFC
	cmp	r0, r3
	bls	3f
	ldr	r1, =sf_ctx		@ $FFFD-$FFFF: slot = page[v & mask]
	ldr	r3, [r1, #CTX_MASK]
	ands	r2, r3
	lsls	r2, r2, #2
	ldr	r3, [r1, #CTX_PAGES]
	ldr	r2, [r3, r2]
	ldr	r3, =0xFFFD
	subs	r0, r0, r3
	lsls	r0, r0, #2
	str	r2, [r1, r0]
	movs	r2, #0
	mvns	r2, r2
	mov	r8, r2
3:	ldr	r2, [r7, #SIO_IN]
	lsls	r2, r2, #6
	bpl	3b
	b	wait\@

	.ltorg
	.size \name, . - \name
	.endm

	SERVE_FLASH serve_flash_asm, .time_critical, 0x50100800, 11, 0		@ MAP_RAM
	SERVE_FLASH serve_flash_sms_asm, .text, 0x2002C000, 13, 1	@ SMS_RAM
