# ProMote as an Aroma plugin

`promote.wps` brings ProMote into every IOS that Wii mode starts, and into the Wii games on
the Wii U Menu (Wii VC: eShop games and injects), with no cIOS slot of its own. It installs nothing on
the console: all of it is in memory, made anew at each start. The one thing it changes that
stays is a setting of the console's: before a Wii VC game, it chooses the GamePad as controller
and, if it was to be on the TV only, the picture on both screens.

- `src/main.cpp`: at the console's start, reads the two boot programs (`c2w.img`: Wii mode's and
  Wii VC's) from the console, has them changed, and puts the copies on the system's RAM disk.
  The settings, and the GamePad switched on when a Wii VC game starts.
- `src/start_screen.cpp`: passes by the Wii U Menu's question where Wii mode's picture goes.
- `src/slot_menu.cpp`: the settings' pages for the eight layouts, and storing them. The layouts
  themselves and how they come: `../include/slots.h` and `../source/slots.c`, the module's too.
- `src/c2w_patch.c`: checks each file by its SHA-1 and puts the hook into it. Another
  version is refused. The user's layouts go into the module's data there, so a change in the
  settings only makes the two files again. The console's key is read for this at run time and never kept.
- `src/mcp_switch.h`: makes the system start each with its copy, or with its own again.
  Each word is checked first: unknown ones are left alone and the plugin stays off.
- `src/slot_scan.c`: finds the cIOS slots that have a fakemote or ProMote of their own.
- `../source/gamepad.c`: the GamePad as a controller, from what the Wii VC's IOS reads of it. For
  the versions of that IOS it knows: svn r569, r570 and r590.
- `../source/gamepad_bus.c`: the GamePad in plain Wii mode, read from its chip by this module itself. The
  plugin has the Wii U tell that chip, before the change to Wii mode, that it's a controller.
- `../source/game_modes.c`: the layout each game was last switched to.
- `hook/`: what goes into the boot programs. In Wii mode (`hook.c`) each IOS hands it on to the next one, and
  starts ProMote with the console's Bluetooth module (OH1). IOS 9 to 22 (early games and Virtual Console) are
  one image, OH1 included: there ProMote is put in place before they start, for both controllers. It stays out of the slots
  found above, and in Nintendont adds only the GamePad unless set otherwise. A Wii VC game brings its whole
  IOS in one image (`fw.img`): `vc.c` adds ProMote to that in memory, and `vc.S` puts it back
  when a game makes that IOS start again. In an image made for Nintendont (GameCube
  injects, forwarders) it's there for the GamePad only, unless set otherwise. One it doesn't know is left as it is.

## Building

Needs devkitARM (the module and the hook), devkitPPC, wut, wups, mbedtls (the wiiu
portlib) and [libmocha](https://github.com/wiiu-env/libmocha).

    # the module, from the repository's top (see the main README)
    cmake -S . -B build -DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/devkitARM.cmake \
        -DFAKEMOTE_WIIU_ONLY=ON -DFAKEMOTE_QUIET_LOG=ON
    cmake --build build
    # the hook with the module in it, then the plugin
    sh wiiu-plugin/hook/build.sh "$PWD/build/FAKEMOTE-friiv.app"
    make -C wiiu-plugin [LIBMOCHA=<libmocha's folder>]

`test/` has checks for a PC. They need files from your own console, which are Nintendo's
and not to be passed on: none are here. `emu.py` (Python with unicorn) runs the real boot
program and IOS kernels through chains of IOS changes, `vc_emu.py` a Wii VC image's start and
restarts. `menu_test.cpp` runs the settings' pages with a made-up settings library.

## Log

If something doesn't work, `sd:/wiiu/promote.log` says what. Make an empty file of that
name to have it written each time. - and + together on a controller save the module's own log to
`/shared2/sys/promote.dbg` in Wii-mode storage; `../tools/dbglog.py` reads it.
