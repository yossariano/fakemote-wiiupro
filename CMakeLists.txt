cmake_minimum_required(VERSION 3.13)

find_program(STRIPIOS stripios REQUIRED)

set(FAKEMOTE_MAJOR 0)
set(FAKEMOTE_MINOR 5)
set(FAKEMOTE_PATCH 1)
execute_process(COMMAND
    git describe --dirty --always --exclude "*"
    OUTPUT_VARIABLE FAKEMOTE_HASH
    OUTPUT_STRIP_TRAILING_WHITESPACE
)

project(
    fakemote
    VERSION ${FAKEMOTE_MAJOR}.${FAKEMOTE_MINOR}.${FAKEMOTE_PATCH}
    LANGUAGES ASM C
)

set(ARCH -mcpu=arm926ej-s -mthumb -mthumb-interwork -mbig-endian)

# The DS4's speaker (the fake Wiimote's sound on a Bluetooth DS4) and the Wii U
# Pro Controller don't both fit in the module's room (link.ld): the speaker is
# left out unless asked for, and the build then fails at the link
option(FAKEMOTE_DS4_SPEAKER "Bluetooth DS4 speaker sound (doesn't fit with the rest)" OFF)
if(FAKEMOTE_DS4_SPEAKER)
    add_compile_definitions(FAKEMOTE_DS4_SPEAKER=1)
endif()

# Without the USB controllers (the DualShock 3 and 4 by cable), for a module
# that serves the Wii U's own controllers only: about 4 KB of room back
option(FAKEMOTE_WIIU_ONLY "Leave out the USB controllers" OFF)
if(FAKEMOTE_WIIU_ONLY)
    add_compile_definitions(FAKEMOTE_WIIU_ONLY=1)
endif()

# Logs whether the Wii U GamePad's state can be read from here (see main.c)
option(FAKEMOTE_DRC_PROBE "Log the GamePad's state, if it's there" OFF)
if(FAKEMOTE_DRC_PROBE)
    add_compile_definitions(FAKEMOTE_DRC_PROBE=1)
endif()

# No log written to the console's storage unless asked for (- and +)
option(FAKEMOTE_QUIET_LOG "Save the diagnostic log on request only" OFF)
if(FAKEMOTE_QUIET_LOG)
    add_compile_definitions(FAKEMOTE_QUIET_LOG=1)
endif()

set(CMAKE_C_STANDARD 11)

add_compile_options(
    ${ARCH}
    -Os
    -g3
    -ffreestanding
    -fomit-frame-pointer
    -ffunction-sections
    -Wall
    -fno-builtin
)

# The module has a fixed amount of room (see link.ld), so everything is built
# for size (-Os above)

set(FAKEMOTE_SOURCES
    source/start.s
    source/main.c
    source/dbglog.c
    source/hci_state.c
    source/injmessage.c
    source/input_device.c
    source/button_map.c
    source/fake_wiimote.c
    source/fake_wiimote_mgr.c
    source/libc.c
    source/wiimote_crypto.c
    source/conf.c
    source/bt_ds4.c
    source/sbc_enc.c
)

# FAKEMOTE.app: the d2x module. FAKEMOTE-friiv.app: Friivolution's, for a clean
# IOS58 (FAKEMOTE_STATIC_HOOKS: OH1 patched in the IOS's WAD, see main.c)
foreach(VARIANT fakemote fakemote_friiv)
    add_executable(${VARIANT} ${FAKEMOTE_SOURCES})
    target_include_directories(${VARIANT} PRIVATE include)
    target_compile_definitions(${VARIANT} PRIVATE
        FAKEMOTE_MAJOR=${FAKEMOTE_MAJOR}
        FAKEMOTE_MINOR=${FAKEMOTE_MINOR}
        FAKEMOTE_PATCH=${FAKEMOTE_PATCH}
        FAKEMOTE_HASH=${FAKEMOTE_HASH}
    )
    target_link_libraries(${VARIANT} PRIVATE cios-lib gcc embedded-game-controller)
    target_link_options(${VARIANT} PRIVATE
        ${ARCH}
        -nostartfiles
        -nostdlib
        -Wl,-T,${CMAKE_CURRENT_SOURCE_DIR}/link.ld,-Map,${VARIANT}.map
        -Wl,--gc-sections
        -Wl,-static
    )
endforeach()
target_compile_definitions(fakemote_friiv PRIVATE FAKEMOTE_STATIC_HOOKS=1)

add_custom_target(app ALL
    DEPENDS ${CMAKE_BINARY_DIR}/FAKEMOTE.app ${CMAKE_BINARY_DIR}/FAKEMOTE-friiv.app
)

add_custom_command(
    DEPENDS fakemote
    OUTPUT ${CMAKE_BINARY_DIR}/FAKEMOTE.app
    COMMAND ${STRIPIOS} fakemote.elf ${CMAKE_BINARY_DIR}/FAKEMOTE.app
)

add_custom_command(
    DEPENDS fakemote_friiv
    OUTPUT ${CMAKE_BINARY_DIR}/FAKEMOTE-friiv.app
    COMMAND ${STRIPIOS} fakemote_friiv.elf ${CMAKE_BINARY_DIR}/FAKEMOTE-friiv.app
)

# Fixes to embedded-game-controller's USB backend and drivers that aren't
# upstream yet (see patches/): applied to the submodule's working tree, once.
# .gitmodules ignores the submodule's changes, so the tree (and the version
# hash) stays clean.
set(EGC_DIR ${CMAKE_CURRENT_SOURCE_DIR}/embedded-game-controller)
set(EGC_PATCHES
    ${CMAKE_CURRENT_SOURCE_DIR}/patches/egc-usb-fixes.patch
    # FAKEMOTE_WIIU_ONLY: no USB controller drivers
    ${CMAKE_CURRENT_SOURCE_DIR}/patches/egc-wiiu-only.patch
)
foreach(EGC_PATCH ${EGC_PATCHES})
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${EGC_PATCH})
    # (safe.directory: the tree may belong to another user, in a container)
    execute_process(
        COMMAND git -c safe.directory=* -C ${EGC_DIR} apply --reverse --check ${EGC_PATCH}
        RESULT_VARIABLE EGC_PATCH_APPLIED
        OUTPUT_QUIET ERROR_QUIET
    )
    if(NOT EGC_PATCH_APPLIED EQUAL 0)
        execute_process(
            COMMAND git -c safe.directory=* -C ${EGC_DIR} apply ${EGC_PATCH}
            RESULT_VARIABLE EGC_PATCH_FAILED
        )
        if(NOT EGC_PATCH_FAILED EQUAL 0)
            message(FATAL_ERROR "Can't apply ${EGC_PATCH} to ${EGC_DIR}: "
                "refresh the patch, or drop it if egc has the fixes now")
        endif()
        message(STATUS "Applied ${EGC_PATCH}")
    endif()
endforeach()

add_subdirectory(embedded-game-controller)
