# CANVAS

Turns the M-VAVE FM-1's 240 x 240 screen into a pixel art canvas.

[![Sunset lake, painted in CANVAS](docs/card.png)](https://saeen007.github.io/canvas/)

[Play in your browser](https://saeen007.github.io/canvas/play/) · [One-minute video](https://saeen007.github.io/canvas/) ·
[Cheat sheet](https://saeen007.github.io/canvas/cheatsheet.html)

**Version 1.0**, tested on a real FM-1. [Download it](https://github.com/saeen007/canvas/releases/latest). By Junaid Syed.

It doesn't read other firmwares' projects or samples. It keeps its pictures in the FM-1's flash, so it may overwrite what another firmware saved there: back that up first.

| Control | What it does |
| --- | --- |
| SELECT | move left / right |
| K1 | move up (turn right) / down (turn left) |
| PRESETS | grid size, on any picture: 16, 24, 40, 60, 120 or 240 cells a side |
| PLAY | paint; hold it and turn to draw a line |
| REC | erase, the same way |
| SEQ | keep the pen down, so both hands can turn |
| Piano keys | 27 colours, one a key (K2 steps through them) |
| ALGORITHM | nine shades of the colour: right adds white, left adds black |
| SEL | pick up the colour under the cursor |
| ARP | fill an area |
| OCT- / OCT+ | undo / redo |
| K3 / K4 | brush size / zoom |
| LFO | mirror: left-right, up-down, both |
| REC + HOME | hold REC, press HOME: clear everything (OCT- brings it back) |
| ENV / FX | grid lines on or off / black or white paper |
| HOME | just the picture |
| SAVE | save now (it also saves itself after about 10 seconds without a change) |
| GLO | the six pictures: SELECT picks, PLAY opens, K1 sets a new one's size, REC held deletes |
| EDIT | this list, on the screen |

A smaller grid keeps less detail; turning back before you draw again, or OCT-, restores it. Six pictures fit in the flash unless several are 240 x 240 with a great many shades; then it says NO ROOM and keeps the
picture on the screen until one is deleted. Turning MASTER down silences the paint sounds.

Build: `./build.sh` (needs fm1-base and JieLi's toolchain). Simulator tests: `test/sim.sh test/basic.txt /tmp/out`.

Built on fm1-base by Charles Vestal and felucca-bsp by Leo Kuroshita. Licence: MPL-2.0.
