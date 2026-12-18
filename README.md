# *_fakemote_*
_A Wii cIOS module that fakes Wiimotes from the input of USB game controllers._

## Features

### Supported USB game controllers
| Device Name              | Vendor Name | Vendor ID | Product ID |
|:------------------------:|:-----------:|:---------:|:----------:|
| PlayStation 3 Controller | Sony Corp.  | 054c      | 0268       |
| DualShock 4 [CUH-ZCT1x]  | Sony Corp.  | 054c      | 05c4       |
| DualShock 4 [CUH-ZCT2x]  | Sony Corp.  | 054c      | 09cc       |

- DS3 and DS4 support includes LEDs, rumble, and the accelerometer
- A DS4 connected over Bluetooth plays the Wii Remote speaker's sound on its own speaker (a test tone, Share+touchpad click, is built with `-DBT_DS4_TEST_TONE`). Known issue: its sound can crackle, the game's packets to its Wii Remotes going first in the Bluetooth controller's buffers (they're all the game's, as on a Wii without fakemote: with fewer, a game dropped its player 2)
- DS4's touchpad is used to emulate the Wiimote IR Camera pointer
- Both controllers emulate a Wiimote with an extension: Nunchuk, none or Classic Controller. Press L2+R2+L3+R3 to cycle through them (L1+L3 on controllers without L2 and R2). Virtual Console titles start with the Classic Controller, everything else with the Nunchuk; a choice made with the combo stays for that title
- A DS4's touchpad is the IR pointer (direct mode). Without a touchpad, or in the Classic Controller layout, there are three IR pointer emulation modes: direct (touchpad, only for DS4), analog axis relative (move the pointer with the right analog) and analog axis absolute (the pointer is moved proportionally to the right analog starting from the center). Press R1+R3 to switch between them

### Wii U Pro Controller (Bluetooth)
A Wii U Pro Controller the console is paired with connects when one of its buttons is
pressed, and is a Wii Remote with a Nunchuk (or none, or a Classic Controller: ZL+ZR+both
stick clicks cycles through them) for the game. All four of its LEDs are lit until it's a
player.

| Pro Controller | Nunchuk | Sideways Wii Remote | Classic Controller |
|:--|:--|:--|:--|
| Left stick | Nunchuk stick | D-pad | Left stick |
| Right stick | Pointer | Pointer | Right stick |
| D-pad | D-pad | D-pad, turned | D-pad |
| A / B | A / B | 1 / 2 | A / B |
| Y / X | 1 / 2 | 1 / 2 | Y / X |
| L / ZL | C / Z | A / B | L / ZL |
| R | Shake the Wii Remote | Shake | R |
| ZR | B | B | ZR |
| Left stick click | Shake the Nunchuk | | |
| Right stick click | Shake the Wii Remote | Shake | |
| + / - / HOME | + / - / HOME | + / - / HOME | + / - / HOME |

R with the D-pad (or the right stick's click with the D-pad, the only way out of the
Classic Controller's layout, where R and the D-pad are the game's) chooses the layout: left the sideways Wii Remote, right the Classic
Controller, up the Nunchuk with a pointer that springs back to the center, down the
Nunchuk with a pointer that stays where it's left. The choice is shown on the LEDs for a
moment (the left two, the right two, the inner two, the outer two) with a short buzz.
Holding R and moving the right stick tilts the Wii Remote instead of pointing with it:
flat at rest, on its side or on end with the stick pushed all the way.
R with the right stick's click hides the pointer (as a Wii Remote pointed away from the
screen), or brings it back.

It has no motion sensor: a shake swings the accelerometer for as long as the button is
held (a third of a second at least). - and + together save the diagnostic log. One that
isn't in the console's own list of paired controllers (paired on the Wii U side only) is
taken on trial when it asks to connect, and kept if it says it's a Wii U Pro Controller.

The module has no room for this and the Bluetooth DS4's speaker both: the speaker is left
out unless the build is configured with `-DFAKEMOTE_DS4_SPEAKER=ON` (which then doesn't
link until room is made).

## Installation
1) Download [d2x cIOS Installer for regular Wii](https://wii.hacks.guide/cios.html)/[d2x cIOS Installer for vWii](https://wiiu.hacks.guide/#/vwii-modding) and extract it to the SD card
2) Copy `FAKEMOTE.app` to the d2x cIOS Installer directory that contains the modules of the cIOS version you want to install.
   For example, for `d2x-v10-beta52` copy `FAKEMOTE.app` to `sd:/apps/d2x-cIOS-Installer-Wii/v10/beta52/d2x-v10-beta52`
3) Open d2x cIOS Installer's `ciosmaps.xml` (located at `sd:/apps/d2x-cIOS-Installer-Wii/ciosmaps.xml`) and do the following:
   1) Locate the line containing the base IOS version you want to install. It starts with `<base ios=`.
      For base IOS 57:
      ```xml
      <base ios="57" version="5918" contentscount="25" modulescount="6">
      ```
   3) Increase `modulescount` and `contentscount` by 1.
      For base IOS 57:
      ```xml
      <base ios="57" version="5918" contentscount="26" modulescount="7">
      ```
   3) Add a `<content>` entry for `FAKEMOTE` after the last `<content module>`.
      Note that the `id` attribute must be set to the highest number among the
      existing content entries within the chosen IOS base, plus 1 (in
      hexadecimal format).
      For base IOS 57:
      ```xml
      <content id="0x23" module="FAKEMOTE" tmdmoduleid="-1"/>
      ```
4) Run d2x cIOS Installer and install the cIOS

### Friivolution and Nintendont (slot 200)
Both build their IOS from a stock IOS58 kernel, and d2x's `mload` breaks Friivolution's
module loading. They use a second IOS instead: IOS58 with fakemote's second build
(`FAKEMOTE-friiv.app`, built with `FAKEMOTE.app`) added, and OH1 patched in the WAD
itself to call it. No `mload` is needed. Build it from a clean IOS58 WAD and install it to
slot 200 with a WAD manager that accepts fakesigned WADs:
```
tools/friiv_ios.py IOS58-64-v6175.wad build/Release/FAKEMOTE-friiv.app --slot 200 --out IOS200-friivolution-fakemote.wad
```
The [Friivolution](https://github.com/itskobold/friivolution_fork) and
[Nintendont](https://github.com/itskobold/Nintendont) forks use slot 200 when it's
installed. Under Nintendont, a controller starts with the Classic Controller. Known
limitation: a Bluetooth DS4 doesn't control GameCube games in Nintendont yet.

## Usage
- You can install [Priiloader](https://wii.hacks.guide/priiloader.html) and change the IOS slot to use when running System Menu and disc games:
   - [Enter Priiloader Menu](https://wii.hacks.guide/priiloader.html#section-iii---entering-priiloader) > Settings > Use System Menu IOS (off) > IOS to use for SM (System Menu)
- You can configure your USB loader to specify the IOS slot to use when running the loader and/or games

## Notes
- This has only been tested with base IOS 57 and 58
- Use base IOS 58 to have compatibility with both USB ports
- This is still in beta-stage, therefore it might not work as expected

## Compilation

##### 1) Install `devkitARM`
- Download and install [devkitARM](https://devkitpro.org/wiki/Getting_Started)
   - Make sure to install the `devkitarm-cmake` package when using `pacman`

##### 2) Install `stripios`
1) Download `stripios`'s source code from [Leseratte's d2xl cIOS](https://github.com/Leseratte10/d2xl-cios/tree/master/stripios)
2) Compile it:
   ```bash
   g++ main.cpp -o stripios
   ```
3) Install it:
   ```bash
   cp stripios $DEVKITPRO/tools/bin
   ```

##### 3) Build `FAKEMOTE.app`
The configure step applies the fixes in `patches/` to the `embedded-game-controller` submodule (once).

1. `mkdir build && cd build`
2. Configure it with CMake. Two options:\
  &ensp;a. `arm-none-eabi-cmake ..`\
  &ensp;b. `cmake -DCMAKE_TOOLCHAIN_FILE:FILEPATH=$DEVKITPRO/cmake/devkitARM.cmake ..`
3. `make` (or `ninja` if configured with `-G Ninja`)
4. `FAKEMOTE.app` will be generated

I recommend passing `-DCMAKE_COLOR_DIAGNOSTICS:BOOL=TRUE`, especially when using Ninja.

##### The Wii U Pro Controller build
The module has a fixed amount of room, and the Pro Controller's layouts don't fit next to
the USB controllers. The build given out for the Wii U is configured with:

- `-DFAKEMOTE_WIIU_ONLY=ON`: no USB controller drivers (DualShock 3 and 4 by cable).
  Without it the link fails for lack of room.
- `-DFAKEMOTE_QUIET_LOG=ON`: the diagnostic log is written only when asked for (- and +),
  not at every start.

## Credits
- [Dolphin emulator](https://dolphin-emu.org/) developers
- [Wiibrew](https://wiibrew.org/) contributors
- [d2x cIOS](https://github.com/davebaol/d2x-cios) developers
- [Aurelio Mannara](https://twitter.com/AurelioMannara/)
- _neimod_, for their [Custom IOS Module Toolkit](http://wiibrew.org/wiki/Custom_IOS_Module_Toolkit)
- Everybody else who helped me!
- ...and everybody who made Wii's scene a reality! 👍

## Disclaimer
````
THIS APPLICATION COMES WITH NO WARRANTY AT ALL, NEITHER EXPRESSED NOR IMPLIED.
NO ONE BUT YOURSELF IS RESPONSIBLE FOR ANY DAMAGE TO YOUR WII CONSOLE BECAUSE OF A IMPROPER USAGE OF THIS SOFTWARE.
````
