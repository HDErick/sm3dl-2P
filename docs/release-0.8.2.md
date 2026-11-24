Source only, as before: the game's code is generated from your own dump, so there is no NRO here (see the README's Install and Building sections).

## New since 0.8.1

- **Thorhax intro** at startup, while the port loads behind it. The first 3 seconds cannot be skipped; after that A, B, X, Y, plus, minus, L, R, ZL or ZR ends it, and minus and plus together at any time. The game is held just before its first picture, so its logo is not missed.
- **Homebrew menu:** the name is Super Mario 3D Land NX, the author Thorhax, and the version is the port's own (every build before showed 0.0.1).
- For test runs: an empty `intro_off.txt` in the game folder leaves the intro out.

## Tested
- On the console, two starts to the title screen: the intro in full (169 of 169 frames, none late; the build before the last change, which only sets where the game's sound starts) and skipped with A (this code; the press does not reach the game), then the game's logo at 60 pictures a second and a clean quit.

## Not yet confirmed
- HOME or sleep during the intro; the game's first jingle after it (checked in pictures, not by ear).
- StreetPass.
