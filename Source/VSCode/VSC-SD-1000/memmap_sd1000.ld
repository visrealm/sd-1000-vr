/* PiCOLECO memory map (derived from the pico-sdk 2.2.0 rp2040 memmap_default.ld).
 *
 * The bottom 192k of main RAM is the cartridge ROM buffer. The top 64k holds
 * all of the firmware's code and constants (copied there from flash at boot,
 * as .data), so that core 0 never reads the flash while a game runs: pages of
 * big ROMs are read from the flash by core 1, which has to have it to itself.
 * Only boot code and the menu's ROM image stay in the flash.
 * The serving loops, .bss and both stacks live in the 8k of "scratch" RAM.
 *
 * State that is only needed while no game is loaded (flash FS map, directory
 * listing, FatFS scratch...) lives in the ".svc" zone, which overlays the top
 * of the ROM buffer. See svc_enter()/svc_leave() in coleco_cart.c.
 */
MEMORY
{
    INCLUDE "pico_flash_region.ld"
    ROMBUF(rwx) : ORIGIN = 0x20000000, LENGTH = 192k
    CODE(rwx) : ORIGIN = 0x20030000, LENGTH = 64k
    RAM(rwx) : ORIGIN = 0x20040000, LENGTH = 8k
}

ENTRY(_entry_point)

SECTIONS
{
    /* Second stage bootloader is prepended to the image. It must be 256 bytes big
       and checksummed. It is usually built by the boot_stage2 target
       in the Raspberry Pi Pico SDK
    */

    .flash_begin : {
        __flash_binary_start = .;
    } > FLASH

    .boot2 : {
        __boot2_start__ = .;
        KEEP (*(.boot2))
        __boot2_end__ = .;
    } > FLASH

    ASSERT(__boot2_end__ - __boot2_start__ == 256,
        "ERROR: Pico second stage bootloader must be 256 bytes in size")

    /* The second stage will always enter the image at the start of .text.
       The debugger will use the ELF entry point, which is the _entry_point
       symbol if present, otherwise defaults to start of .text.
       This can be used to transfer control back to the bootrom on debugger
       launches only, to perform proper flash setup.
    */

    .text : {
        __logical_binary_start = .;
        KEEP (*(.vectors))
        KEEP (*(.binary_info_header))
        __binary_info_header_end = .;
        KEEP (*(.embedded_block))
        __embedded_block_end = .;
        KEEP (*(.reset))
        /* (everything else runs from RAM: .data below) */
        *(.init)
        *(.fini)
        /* Pull all c'tors into .text */
        *crtbegin.o(.ctors)
        *crtbegin?.o(.ctors)
        *(EXCLUDE_FILE(*crtend?.o *crtend.o) .ctors)
        *(SORT(.ctors.*))
        *(.ctors)
        /* Followed by destructors */
        *crtbegin.o(.dtors)
        *crtbegin?.o(.dtors)
        *(EXCLUDE_FILE(*crtend?.o *crtend.o) .dtors)
        *(SORT(.dtors.*))
        *(.dtors)

        . = ALIGN(4);
        /* preinit data */
        PROVIDE_HIDDEN (__preinit_array_start = .);
        KEEP(*(SORT(.preinit_array.*)))
        KEEP(*(.preinit_array))
        PROVIDE_HIDDEN (__preinit_array_end = .);

        . = ALIGN(4);
        /* init data */
        PROVIDE_HIDDEN (__init_array_start = .);
        KEEP(*(SORT(.init_array.*)))
        KEEP(*(.init_array))
        PROVIDE_HIDDEN (__init_array_end = .);

        . = ALIGN(4);
        /* finit data */
        PROVIDE_HIDDEN (__fini_array_start = .);
        *(SORT(.fini_array.*))
        *(.fini_array)
        PROVIDE_HIDDEN (__fini_array_end = .);

        *(.eh_frame*)
        . = ALIGN(4);
    } > FLASH

    .rodata : {
        /* the menu's ROM image: only read while the menu is put in ROM[] */
        *(.rodata.menu_rom)
        . = ALIGN(4);
        *(SORT_BY_ALIGNMENT(SORT_BY_NAME(.flashdata*)))
        . = ALIGN(4);
    } > FLASH

    .ARM.extab :
    {
        *(.ARM.extab* .gnu.linkonce.armextab.*)
    } > FLASH

    __exidx_start = .;
    .ARM.exidx :
    {
        *(.ARM.exidx* .gnu.linkonce.armexidx.*)
    } > FLASH
    __exidx_end = .;

    /* Machine inspectable binary information */
    . = ALIGN(4);
    __binary_info_start = .;
    .binary_info :
    {
        KEEP(*(.binary_info.keep.*))
        *(.binary_info.*)
    } > FLASH
    __binary_info_end = .;
    . = ALIGN(4);

    .ram_vector_table (NOLOAD): {
        *(.ram_vector_table)
    } > RAM

    .uninitialized_data (NOLOAD): {
        . = ALIGN(4);
        *(.uninitialized_data*)
    } > RAM

    /* Code that is only needed while the service zone is alive: the SDK's
       flash erase/program routines, which have to run from RAM. They live at
       the bottom of the service zone instead of in the always-on 8k, and
       svc_enter() copies them in from flash each time the zone is set up.
       (Listed before .data so that it gets first pick of the input sections.) */
    __svc_size = 104k;
    .svc_code ORIGIN(ROMBUF) + LENGTH(ROMBUF) - __svc_size :
    {
        __svc_code_start__ = .;
        *flash.c.o*(.time_critical*)
        *(.svc_code*)
        . = ALIGN(4);
        __svc_code_end__ = .;
    } > ROMBUF AT> FLASH
    __svc_code_source__ = LOADADDR(.svc_code);

    .data : {
        __data_start__ = .;
        *(vtable)

        /* the SDK's own "time critical" code (USB, mutexes) is not ours: it
         * goes here, and the scratch RAM keeps only the serving loops */
        *dcd_rp2040.c.o*(.time_critical*)
        *rp2040_usb.c.o*(.time_critical*)
        *usbd.c.o*(.time_critical*)
        *mutex.c.o*(.time_critical*)
        *libc.a:*(.time_critical*)
        *libgcc.a:*(.time_critical*)
        *pico_*.c.o*(.time_critical*)
        *hardware_*.c.o*(.time_critical*)
        *(.text*)
        . = ALIGN(4);
        *(.rodata*)
        . = ALIGN(4);

        *(.data*)

        . = ALIGN(4);
        *(.after_data.*)
        . = ALIGN(4);
        /* preinit data */
        PROVIDE_HIDDEN (__mutex_array_start = .);
        KEEP(*(SORT(.mutex_array.*)))
        KEEP(*(.mutex_array))
        PROVIDE_HIDDEN (__mutex_array_end = .);

        . = ALIGN(4);
        *(.jcr)
        . = ALIGN(4);
    } > CODE AT> FLASH

    .tdata : {
        . = ALIGN(4);
		*(.tdata .tdata.* .gnu.linkonce.td.*)
        /* All data end */
        __tdata_end = .;
    } > CODE AT> FLASH
    PROVIDE(__data_end__ = .);

    /* __etext is (for backwards compatibility) the name of the .data init source pointer (...) */
    __etext = LOADADDR(.data);

    /* Cartridge ROM buffer: 192k of main RAM, with the service zone on top.
       (Listed before .bss so that it gets first pick of the input sections.) */
    PROVIDE(ROM = ORIGIN(ROMBUF));
    .svc (NOLOAD) :
    {
        __svc_start__ = .;
        *(.svc_bss*)
        /* flash programming only happens while the service zone is alive, and
         * svc_enter() zeroes the zone, so boot2_copyout gets re-made each time */
        *flash.c.o*(.bss*)
        . = ALIGN(4);
        __svc_end__ = .;
    } > ROMBUF

    .tbss (NOLOAD) : {
        . = ALIGN(4);
        __bss_start__ = .;
        __tls_base = .;
        *(.tbss .tbss.* .gnu.linkonce.tb.*)
        *(.tcommon)

        __tls_end = .;
    } > RAM

    .bss (NOLOAD) : {
        . = ALIGN(4);
        __tbss_end = .;

        *(SORT_BY_ALIGNMENT(SORT_BY_NAME(.bss*)))
        *(COMMON)
        . = ALIGN(4);
        __bss_end__ = .;
    } > RAM

    .heap (NOLOAD):
    {
        __end__ = .;
        end = __end__;
        KEEP(*(.heap*))
    } > RAM
    /* historically on GCC sbrk was growing past __HeapLimit to __StackLimit, however
       to be more compatible, we now set __HeapLimit explicitly to where the end of the heap is */
    __HeapLimit = .;

    /* Start and end symbols must be word-aligned */
    /* the loops that serve the console's bus, out of core 0's way */
    .scratch_x : {
        __scratch_x_start__ = .;
        *(.time_critical*)
        *(.scratch_x.*)
        . = ALIGN(4);
        __scratch_x_end__ = .;
    } > RAM AT > FLASH
    __scratch_x_source__ = LOADADDR(.scratch_x);

    .scratch_y : {
        __scratch_y_start__ = .;
        *(.scratch_y.*)
        . = ALIGN(4);
        __scratch_y_end__ = .;
    } > RAM AT > FLASH
    __scratch_y_source__ = LOADADDR(.scratch_y);

    /* .stack*_dummy section doesn't contains any symbols. It is only
     * used for linker to calculate size of stack sections, and assign
     * values to stack symbols later
     *
     * stack1 section may be empty/missing if platform_launch_core1 is not used */

    /* by default we put core 0 stack at the end of scratch Y, so that if core 1
     * stack is not used then all of SCRATCH_X is free.
     */
    .stack1_dummy (NOLOAD):
    {
        *(.stack1*)
    } > RAM
    .stack_dummy (NOLOAD):
    {
        KEEP(*(.stack*))
    } > RAM


    .flash_end : {
        KEEP(*(.embedded_end_block*))
        PROVIDE(__flash_binary_end = .);
    } > FLASH

    /* stack limit is poorly named, but historically is maximum heap ptr */
    __StackTop = ORIGIN(RAM) + LENGTH(RAM);
    __StackBottom = __StackTop - SIZEOF(.stack_dummy);
    __StackLimit = __StackBottom;
    /* core 1 runs on its own small static stack (see coleco_cart.c) */
    __StackOneTop = __StackBottom;
    __StackOneBottom = __StackBottom;
    __ram_free = __StackBottom - __HeapLimit;
    PROVIDE(__stack = __StackTop);

    /* picolibc and LLVM */
    PROVIDE (__heap_start = __end__);
    PROVIDE (__heap_end = __HeapLimit);
    PROVIDE( __tls_align = MAX(ALIGNOF(.tdata), ALIGNOF(.tbss)) );
    PROVIDE( __tls_size_align = (__tls_size + __tls_align - 1) & ~(__tls_align - 1));
    PROVIDE( __arm32_tls_tcb_offset = MAX(8, __tls_align) );

    /* llvm-libc */
    PROVIDE (_end = __end__);
    PROVIDE (__llvm_libc_heap_limit = __HeapLimit);

    /* Check if data + heap + stack exceeds RAM limit */
    ASSERT(__StackBottom >= __HeapLimit, "always-on RAM (8k) overflowed into the core 0 stack")
    ASSERT(__svc_end__ <= ORIGIN(ROMBUF) + LENGTH(ROMBUF), "service zone overflowed")

    ASSERT( __binary_info_header_end - __logical_binary_start <= 256, "Binary info must be in first 256 bytes of the binary")
    /* todo assert on extra code */
}

