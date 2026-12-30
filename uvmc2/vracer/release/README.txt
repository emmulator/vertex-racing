VERTEX RACING  -  Genesis / Mega Drive edition for the UVMC2
=============================================================

Virtua Racing (Sega Genesis / Mega Drive, the SVP cartridge) played on a
Vectrex through the UVMC2 cartridge.  The game's own code runs from YOUR copy
of its ROM, and its polygons are drawn as vectors.

No game data is in this package.  You need your own dump of the ROM:
Virtua Racing (USA), 2 MB.  It is the only version this was made and tested
with.

Sound comes from the UVMC2's audio jack only, not from the Vectrex speaker.


Install
-------

As a package (.uvp, the UVMC2 SDK's one-file format), if the SDK's
installer (installer.um2) is on your card; the cartridge does not install
packages by itself:

1. Copy vertex-racing-<version>.uvp to the root of the UVMC2's SD card.
2. Start the installer from the cartridge's menu, like a game.  It
   installs the package, in the "Sega" group.
3. Copy your ROM to the card as

       vertex-racing/VR.MD

By hand, with any menu: copy what is inside card/
to the root of the SD card,

       vertex-racing.um2
       vertex-racing/CODE300.DAT

then your ROM as vertex-racing/VR.MD, and start vertex-racing.um2 from the
UVMC2's menu.  The two files belong together: always copy both.


First run
---------

The game makes a few files of its own in vertex-racing/ the first time they are
needed.  They come from your ROM, so they are not in this package:

  - The demo.  The first time the demo plays it is recorded ("RECORDING
    DEMO" on the screen); let it run to the end, about three minutes.  After
    that it plays from the card.
  - Each course, gearbox and level the first time you race it ("STARTING
    RACE, FIRST TIME, PLEASE WAIT").  Later starts are quick.  A build of
    your own (make bundle) comes with all of them.
  - The mode screen, once.
  - Your records (SCORES.DAT).

If a file is damaged or from another version, delete it from vertex-racing/ and the
game makes it again.  Keep VR.MD, CODE300.DAT and, if you care for them, your
records in SCORES.DAT.


Controls
--------

  Stick left / right   steer
  Stick up             gas
  Stick down           brake
  Button 1             shift down
  Button 2             shift up        (manual gearbox)
  Button 3             view
  Button 4             pause
  Buttons 1 + 2 held   leave the race

In the menus button 4 chooses and button 1 goes back.

The controls can be changed: CONTROLS, the last row of the OPTIONS screen,
opens a page with the six of them (gas, brake, the two shifts, view, pause).
Choose a control, then press the button or push the stick up or down for it;
the two swap.  DEFAULTS puts them back, BACK returns to the options.  The
choice is kept on the card.  The menus stay on the printed buttons, and
leaving a race stays on buttons 1 + 2.


The HUD
-------

HUD, the second row of the OPTIONS screen, has three settings:

  MINIMAL   speed, time left, place, gear, the engine-speed bar; a finished
            lap's time shows for four seconds
  MEDIUM    also the lap's running time in the upper right corner, and a
            mark at 14,000 on the engine-speed bar
  FULL      also the names SPD and TIME before the two numbers

Every readout has the same place at all three settings.  The more the HUD
draws, the less beam time is left for scenery: MEDIUM and FULL each cost a
little of the picture's detail in busy moments.  The choice is kept on the
card.
Hold buttons 2 + 3 before the game is started, and keep them held until it
appears, for the UVMC2's screen calibration (the game looks once, as it
starts).

For a printed overlay: the last four pages of that screen (STAGE W, H, X, Y)
stretch and move this game's picture alone until it sits under the sheet.
While one of them is chosen the screen shows where the game draws: the edge
of its field, the HUD's readouts as boxes, the engine-speed bar and the
player's car in the view the race starts in.
They are kept on the card and leave other games as they are.


Speed
-----

This package runs the SVP's 3D code on an interpreter, which works with any
copy of the ROM but is slower.  Building the game yourself with your ROM
(`make bundle ROM=...`, see the source repository) translates that code at
build time and runs faster.  A build made that way contains code from the
ROM and is for your own use only: do not share it.


Credits and licences
--------------------

See NOTICES.txt.  Virtua Racing is (C) 1994 SEGA; this project is not
affiliated with or endorsed by SEGA.
