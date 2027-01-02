# ProMote: the Wii U Pro Controller and GamePad in Wii mode
_For the Wii U's Wii mode (vWii): a Wii U Pro Controller or the Wii U GamePad plays Wii games
as a Classic Controller, a Wii Remote + Nunchuk, or a Wii Remote on its own, with eight
layouts you can remap._

A fork of [fakemote](https://github.com/xerpi/fakemote) by xerpi, by way of
[itskobold's](https://github.com/itskobold/fakemote). The DualShock 3 and 4 support of
those is still in the source but left out of this build to make room: use theirs for
those controllers.

## Controls
The GamePad, or a Wii U Pro Controller the console is paired with, connects when one of its
buttons is pressed. There are eight layouts: hold the right stick click (R3) and press the D-pad, A, B,
X or Y. The LEDs show which one is on, with a short buzz. **It starts as a Classic Controller**
unless set otherwise.

| R3 + | Layout, as it comes | LEDs |
|:--|:--|:--|
| Right | Classic Controller | right two |
| Up | Wii Remote + Nunchuk, pointer snaps back to the center | inner two |
| Down | Wii Remote + Nunchuk, pointer stays where you leave it | outer two |
| Left | Sideways Wii Remote | left two |
| A | Classic Controller, L / ZL and R / ZR swapped | all but the 1st |
| B | Wii Remote + Nunchuk for games with a lot of shaking | all but the 2nd |
| X | Metroid Prime Trilogy | all but the 3rd |
| Y | Upright Wii Remote, no Nunchuk, either stick aims | all but the 4th |

R3 + D-pad:

| Pro Controller | Classic Controller (right) | Remote + Nunchuk (up, down) | Sideways Remote (left) |
|:--|:--|:--|:--|
| Left stick | Left stick | Nunchuk stick | D-pad |
| Right stick | Right stick | Pointer | Pointer |
| D-pad | D-pad | D-pad | D-pad, turned |
| A / B | A / B | A / B | 2 / 1 |
| Y / X | Y / X | 1 / 2 | 1 / 2 |
| L / ZL | L / ZL | C / Z | A / B |
| ZR | ZR | B | B |
| R | R | Shake the Remote | Shake the Remote |
| Left stick click | - | Shake the Nunchuk | - |
| + / - | + / - | + / - | + / - |

R3 + B, X and Y (R3 + A is the Classic Controller with L / ZL and R / ZR swapped):

| Pro Controller | Shaking (B) | Metroid Prime Trilogy (X) | Upright Remote (Y) |
|:--|:--|:--|:--|
| Left stick | Nunchuk stick | Nunchuk stick (move) | Pointer |
| Right stick | Pointer | Pointer | Pointer |
| D-pad | D-pad | Up: shake the Remote, down: D-pad down, left: tilt, right: 1 | D-pad |
| A / B | A / 2 | C (morph ball) / B (jump) | A / B |
| Y / X | Shake the Remote / the Nunchuk | D-pad down (missile) / shake the Nunchuk (grapple) | 1 / 2 |
| L / ZL | C / Z | Minus (visors) / Z (lock on) | A / B |
| ZR | B | A (fire) | B |
| R | Shake the Remote | Plus (beams) | Shake the Remote |
| Left stick click | 1 | - | - |
| + / - | + / - | 1 / 2 | + / - |

- A tap of the right stick click hides the pointer (as a Wii Remote pointed away from
  the screen) or brings it back. The Classic Controller layouts start with it hidden.
- **Asked to press 1 + 2?** Press **HOME** on the Pro Controller instead (*Reconnect* in the
  HOME Menu's Wii Remote Settings).
- Where R shakes the Remote, holding it and moving the right stick tilts the Remote instead of
  pointing with it.
- R3 with ZL (or L) raises the pointer's resting point and range, R3 with ZR (or R) lowers
  them (tap or hold), for this layout and until the game is closed: games differ in where the
  middle is. *Pointer Height* in the settings keeps it.
- In Metroid Prime Trilogy press R3 + X again after choosing a game: the controller
  disconnects once there, and a new connection starts with the default layout.
- It has no motion sensor: a shake swings the accelerometer for as long as the button
  is held (a third of a second at least).
- \- and + together save the diagnostic log.
- A controller paired on the Wii U side only is taken on trial when it asks to connect,
  and kept if it says it's a Wii U Pro Controller.

## Customizing
Everything above can be changed. On the Wii U Menu press **L + D-pad down + minus**, choose
**ProMote**, then **Customize Controls** and a layout:

| Setting | What it does |
|:--|:--|
| Attachment | Classic Controller, Nunchuk or None: what the game sees plugged into the Wii Remote. Each keeps a button mapping of its own. |
| Button Mapping | What each button, and each direction of both sticks, does. Shaking, tilting, aiming and the Nunchuk's stick can go on any of them. |
| Pointer Behavior | *Snap to center*, *Free aim* (stays where you leave it), or *Disabled* (hidden until you tap R3). |
| Pointer Height | Where the pointer rests, in taps of R3 + ZL / ZR: find it in the game, then set it here. |
| Aim Sensitivity | 25% to 300%. |
| Aim Limit (left / right), (up / down) | How far from the center the pointer can go. |
| Reset This Layout | Press A to get the original back. |

**General → Default mode** is the layout games start with (R3 + right as it comes).

**General → Save mode per game** (on as it comes): switch layouts in a game, and it starts with
that layout the next time. It's saved about 3 seconds after you switch, for the last 63 games you
switched in. Homebrew isn't remembered.

Changes in the settings are saved when you close them and apply the next time you start Wii
mode or a Wii game: no restart needed. HOME and the right stick click can't be changed.

## The Wii U GamePad

The GamePad works as a controller in Wii mode, in the Wii Menu, in loaders such
as USB Loader GX and in the games started there, as well as in the Wii games on the Wii U Menu.
It has the same eight layouts, R3 shortcuts and settings as the Pro Controller. Press a button on
it to connect.

- **Starting Wii mode:** the Wii U no longer asks where to show the picture. It goes to the TV
  and the GamePad, to the GamePad alone if there's no TV, or to the TV alone if the GamePad is
  off. **To be asked, hold L on the GamePad while Wii mode starts**; A on the GamePad then
  answers *TV and GamePad*. With *TV only*, the GamePad is off in Wii mode.
- **Both controllers:** use the GamePad, the Pro Controller, or both. Whichever connects first is
  player 1, and a single-player game takes only that one.
- **What it can't do:** no rumble, touch screen or motion, and no LEDs to show the layout.
- If a game disconnects it, wait two seconds and press a button again.
- **Wii games on the Wii U Menu:** ProMote switches the GamePad on by itself, also in games
  with no GamePad option. If a game asks which controller to use, either choice works. For Nintendo's
  own GamePad support instead, set **General → GamePad (Wii U Menu games)** to
  *Nintendo's own support*; the Pro Controller then doesn't connect in games started in GamePad mode.
- **GameCube games in Nintendont:** the GamePad works, as a Classic Controller, and the Pro Controller
  uses Nintendont's own support, rumble included. That goes for Nintendont in Wii mode and for
  injects and forwarders on the Wii U Menu. If one of those asks which controller to use, choose the GamePad.
- **Early games and Virtual Console in Wii mode** (the older IOSes 9 to 22) work with both controllers since
  v0.7. Tested with test apps for each of those IOSes, not yet with a real Virtual Console game.
- **GameCube games in RiftWii** use RiftWii's own controller support, which is for the Pro Controller.

## Installation
Download a release and follow its README. In short: copy `promote.wps` to
`wiiu/environments/aroma/plugins` on the SD card and restart the console (to update, replace it). It's an Aroma
plugin (`wiiu-plugin/`) that brings ProMote into all of Wii mode, and into the Wii games on the
Wii U Menu (eShop games and Wii VC injects); nothing is installed there.

**Not on Aroma? Use [v0.3](https://github.com/yossariano/fakemote-wiiupro/releases).** Up to
then ProMote was a cIOS for one slot, with an installer for it. The plugin stays out of such a
slot, so games that use it don't get the plugin's layouts and settings: set them to IOS 249.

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

The Bluetooth DS4's speaker is left out too, unless configured with
`-DFAKEMOTE_DS4_SPEAKER=ON` (which then doesn't link until room is made).

## Credits

**ProMote**
- [xerpi](https://github.com/xerpi), who made fakemote, which all of this is built on
- [itskobold](https://github.com/itskobold/fakemote), whose Bluetooth controller work ProMote grew out of
- Alberto Mardegan, for [Embedded Game Controller](https://github.com/embedded-game-controller/embedded-game-controller) and work on fakemote
- TeleTubby666, whose measurements of the two Wii mode boot programs helped get the GamePad working
- V10lator, whose c2w_patcher showed the way to starting Wii mode with a changed boot program
- Maschell and the Aroma contributors, for Aroma, its plugin system and libmocha
- [WiiUBrew](https://wiiubrew.org/) contributors
- Everyone who tested it and reported problems

**From fakemote** (xerpi's thanks)
- [Dolphin emulator](https://dolphin-emu.org/) developers
- [Wiibrew](https://wiibrew.org/) contributors
- [d2x cIOS](https://github.com/davebaol/d2x-cios) developers
- [Aurelio Mannara](https://twitter.com/AurelioMannara/)
- _neimod_, for their [Custom IOS Module Toolkit](http://wiibrew.org/wiki/Custom_IOS_Module_Toolkit)
- Everybody else who helped, and everybody who made Wii's scene a reality! 👍

## Disclaimer
````
THIS APPLICATION COMES WITH NO WARRANTY AT ALL, NEITHER EXPRESSED NOR IMPLIED.
NO ONE BUT YOURSELF IS RESPONSIBLE FOR ANY DAMAGE TO YOUR WII CONSOLE BECAUSE OF A IMPROPER USAGE OF THIS SOFTWARE.
````
