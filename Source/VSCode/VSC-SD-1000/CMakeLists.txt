# == DO NOT EDIT THE FOLLOWING LINES for the Raspberry Pi Pico VS Code Extension to work ==
if(WIN32)
    set(USERHOME $ENV{USERPROFILE})
else()
    set(USERHOME $ENV{HOME})
endif()
set(sdkVersion 2.2.0)
set(toolchainVersion 14_2_Rel1)
set(picotoolVersion 2.2.0-a4)
set(picoVscode ${USERHOME}/.pico-sdk/cmake/pico-vscode.cmake)
if (EXISTS ${picoVscode})
    include(${picoVscode})
endif()
# ====================================================================================
cmake_minimum_required(VERSION 3.13)

# The board must be chosen before the SDK is imported, or the SDK falls back to
# "pico" and myboard.h (flash clock divider 4) is silently ignored.
set(PICO_BOARD_HEADER_DIRS ${CMAKE_CURRENT_LIST_DIR} CACHE STRING "" FORCE)
set(PICO_BOARD myboard CACHE STRING "" FORCE)

# initialize the SDK based on PICO_SDK_PATH
# note: this must happen before project()
include(pico_sdk_import.cmake)

project(SD1000_cart)


# initialize the Raspberry Pi Pico SDK
pico_sdk_init()

add_executable(SD1000_cart)

# core 0 stack; whatever is left of the 8k after .data/.bss (the link fails if it does not fit)
set(PICOLECO_STACK_SIZE 3072 CACHE STRING "core 0 stack size")

# bench diagnostics over USB (parktest, flashtest); costs always-on RAM
option(PICOLECO_DIAG "Include diagnostic USB commands" OFF)
if (PICOLECO_DIAG)
    target_compile_definitions(SD1000_cart PRIVATE PICOLECO_DIAG=1)
endif()

# 16megs of flash on purple pico clones
target_compile_definitions(SD1000_cart PRIVATE
    PICO_FLASH_SIZE_BYTES=16777216
    # Lean build: a 256k ROM takes all of main RAM, so everything that must
    # stay alive while a game runs (USB, both stacks...) has to fit in 8k.
    # See memmap_sd1000.ld.
    PICO_HEAP_SIZE=0
    PICO_STACK_SIZE=${PICOLECO_STACK_SIZE}
    PICO_CORE1_STACK_SIZE=4     # core 1 uses its own small stack (sega_cart.c)
    PICO_PANIC_FUNCTION=picoleco_panic
    PICO_MAX_SHARED_IRQ_HANDLERS=1
    PICO_TIME_DEFAULT_ALARM_POOL_MAX_TIMERS=4
    CFG_TUD_TASK_QUEUE_SZ=8
)

target_compile_options(SD1000_cart PRIVATE "-Os")


add_definitions(-DUSE_TINYUSB -DCFG_TUSB_RHPORT0_MODE) 

pico_set_linker_script(SD1000_cart ${CMAKE_CURRENT_SOURCE_DIR}/memmap_sd1000.ld)

target_sources(SD1000_cart PUBLIC
    ${CMAKE_CURRENT_LIST_DIR}/main.c
    ${CMAKE_CURRENT_LIST_DIR}/sega_cart.c
    ${CMAKE_CURRENT_LIST_DIR}/sms_patch.c
    ${CMAKE_CURRENT_LIST_DIR}/serve_flash.S
    ${CMAKE_CURRENT_LIST_DIR}/msc_disk.c
    ${CMAKE_CURRENT_LIST_DIR}/usb_cmd.c
    ${CMAKE_CURRENT_LIST_DIR}/usb_descriptors.c
    ${CMAKE_CURRENT_LIST_DIR}/fatfs_disk.c
    ${CMAKE_CURRENT_LIST_DIR}/flash_fs.c
    ${CMAKE_CURRENT_LIST_DIR}/fatfs/ff.c
    ${CMAKE_CURRENT_LIST_DIR}/fatfs/ffunicode.c
    ${CMAKE_CURRENT_LIST_DIR}/fatfs/diskio.c
) 

target_include_directories(SD1000_cart PUBLIC
    ${CMAKE_CURRENT_LIST_DIR}
    ${CMAKE_CURRENT_LIST_DIR}/fatfs
)

# no float code anywhere: do not link the ROM float tables (512 bytes of RAM)
pico_set_float_implementation(SD1000_cart compiler)
pico_set_double_implementation(SD1000_cart compiler)

# No stdio: the CDC interface carries the command protocol (usb_cmd.c)
pico_enable_stdio_usb(SD1000_cart 0)
pico_enable_stdio_uart(SD1000_cart 0)

# In addition to pico_stdlib required for common PicoSDK functionality, add dependency on tinyusb_device
# for TinyUSB device support
target_link_libraries(SD1000_cart PUBLIC pico_stdlib hardware_flash tinyusb_device pico_multicore pico_bootrom)
#target_link_libraries(SD1000_cart PUBLIC pico_stdlib hardware_flash)

# create map/bin/hex/uf2 file in addition to ELF.
pico_add_extra_outputs(SD1000_cart)


