# blot

A photo frame for the Pimoroni Inky Impression 13.3" (Spectra 6) on a Raspberry Pi. It replaces InkyPi
with two small C++ programs: `blot`, which drives the panel, and `blot-web`, a web page built with
[revet](https://github.com/joedzado/revet).

## What it runs on

| | |
|---|---|
| Panel | Pimoroni Inky Impression 13.3" (EL133UF1, Spectra 6, 1600×1200) |
| Pi | any with a 64-bit OS: Zero 2 W, 3, 4, 5 (built and measured on a Zero 2 W, Debian Trixie) |
| Build machine | a Mac with zig, Conan, CMake and revet; nothing is compiled or installed on the Pi |

`deploy.sh` and the web page build for 64-bit ARM only. The `blot` program alone also builds on the
Pi itself with `make`, and has plain C++ loops for CPUs without 64-bit NEON, so a 32-bit Pi can run
the slideshow and CLI without the web page (not tested).

## Web page

See what's showing, tap a photo to show just that one, rotate or delete photos, resume the slideshow,
upload photos into the folder (optionally showing one right away), and change settings. Nothing
reloads the page: each action swaps the part that changed, and a draw's progress arrives as events.

It listens on port 80 of the Pi. `pi/nftables.conf` lets only the proxy host reach it (set `web_proxy` in that file to its address), so the page
is opened through that proxy, which signs people in. Set `BLOT_LOGOUT_URL` in `/etc/blot-web.env` to show a Sign out button when the proxy sends `Remote-User`.

## CLI

```
blot show <file>          show one photo and stop the slideshow
blot next                 resume the slideshow with the next photo
blot run                  slideshow service (blot.service)
blot set key=value...     change config values
blot check                validate the config file
blot status               print settings and what's showing
blot preview <f> <out>    render to a PNG instead of the panel (works on macOS)
blot thumb <f> <out.jpg>  small JPEG, as the web page shows
blot rotate <f> [cw|ccw|0|90|180|270]   turn a photo; the file isn't changed
blot delete <f>           move a photo into .deleted/ beside it
```

Settings live in `/etc/blot/blot.conf` (a commented copy is in this repo as `blot.conf`). Edit it on the
Pi, replace it with `scp blot.conf user@frame.local:/etc/blot/blot.conf`, or use the web page,
which keeps the file's comments. Changes apply at once (the slideshow watches the file); `blot check` reports bad lines.
Whether a single photo is pinned is runtime state, kept separately in `/var/lib/blot/state`.

| key | default | |
|---|---|---|
| `folder` | `/var/lib/blot/photos` | photos to rotate through (local dir, or any SMB/NFS mount) |
| `interval` | `300` | seconds per photo (min 30) |
| `scan` | `30` | seconds between checks for new photos, which are shown immediately; `0` = off |
| `fit` | `blur` | `blur`: fit over a blurred background; `crop`: fill and crop |
| `saturation` | `0.5` | colour saturation, 0 to 1 |
| `orientation` | `landscape` | how the frame hangs: `landscape` (1600×1200) or `portrait` (1200×1600) |
| `flip` | `0` | `1` if the frame is mounted upside down |

Supports JPEG (with EXIF rotation) and PNG. Photos are picked at random without repeats until the
whole folder has been shown. By default, photos live locally in `/var/lib/blot/photos` (created by
`deploy.sh`) and can be uploaded from the web page or copied over SSH; to serve photos from another
machine, mount an SMB/NFS share on the Pi (for example in `/etc/fstab`) and set `folder=` to the
mount point in `/etc/blot/blot.conf` or the web page's Settings.

## Install

### Build dependencies

For cross-building and deploying both `blot` and `blot-web` from a Mac:

- [revet](https://github.com/joedzado/revet) `0.4.1` (`582ea5d` or later, the first with `linux-arm64` support — see [install instructions](https://github.com/joedzado/revet#quick-start); set `REVET=` if not on `PATH`, or `REVET_FRAMEWORK=<checkout>` for a local tree)
- [zig](https://ziglang.org)
- [CMake](https://cmake.org)
- [Conan](https://conan.io)
- `llvm-strip` (from LLVM; or set `STRIP=`)

For building `blot` alone natively with `make` (on a Pi, or on a Mac without panel support):

- C++17 compiler, `pkg-config`, `libjpeg` (`libjpeg-turbo`), `libpng`, `zlib`, and `libgpiod` (Linux/Pi only)

### Deploy

From a Mac, with the Pi on the network:

```
./deploy.sh user@frame.local
```

`user` is the Pi account the frame will run as (it needs sudo). To leave the argument out, set
`BLOT_HOST` or write it to a file named `.blot-host` here (git ignores it).

This cross-compiles both programs on the Mac, copies them over, keeps the replaced programs as
`/usr/local/bin/blot.prev` and `blot-web.prev`, disables `inkypi` and `frame-watch`, and enables
`blot.service` and `blot-web.service` (port 80). Logs: `journalctl -u blot -u blot-web -f`.

`cross.sh` links jpeg, png, zlib and gpiod statically from Debian Trixie's arm64 packages, so the Pi
needs nothing installed. The packages are pinned; when Debian's mirror drops one, `cross.sh` takes it
from snapshot.debian.org. `make` still builds natively on the Pi or the Mac (Mac: no panel).

Optional: `TIME_SERVER=<host> ./deploy.sh` points the Pi's clock at an NTP server (no internet
fallback), for a Pi kept off the internet; `pi/nftables.conf` is a LAN-only firewall for that setup.
At startup the slideshow waits up to a minute for the first time sync before drawing.

The Pi needs SPI on with no hardware chip select (`dtparam=spi=on` and `dtoverlay=spi0-0cs` in
`/boot/firmware/config.txt`).

## How a draw works

1. The slideshow (`blot run`) sleeps until a file in the state or config folder changes, or the next
   slide or folder check is due. It does not poll.
2. A draw takes the panel lock, then wakes the panel (reset and 17 setup commands) and, at the same
   time, gets the picture.
3. The picture is rendered once per photo. The render (a 4-bit palette PNG, about 0.4 MB) is kept in
   `/var/lib/blot/renders`, named by the photo's path and by everything the picture depends on
   (the file's time and size, its rotation, `fit`, `orientation`, `saturation`). A later draw reads
   it back in about 0.06 s: no fetching the photo, no decoding, resizing or dithering. One render is
   kept per photo, 200 at most; the oldest go first.
4. A first render: JPEGs are decoded at the smallest scale that covers the frame, straight into the
   upright image; resized (and, for `blur`, only the visible bars of the background are made);
   dithered to the six colours. Resize, blur and dither use all four cores.
5. The image is sent and the panel refreshes. Each command waits for the panel's BUSY line and
   10 ms, not Pimoroni's fixed 0.3 s.
6. The slideshow does each draw in a forked child, so what a render touched goes back to the
   system and the service stays under 1 MB.
7. The web page's picture of the panel, `current.png`, is a hard link to the render.

On a Pi Zero 2 W: a draw takes about 37 s, of which the panel's own refresh is 35 s. A first
render costs 0.7 to 1.2 s of CPU and 25 to 32 MB at its peak; idle, the two programs hold about
3 MB and the slideshow wakes a few times a minute.

State, in `/var/lib/blot` (`$BLOT_STATE`):

| file | |
|---|---|
| `state` | slideshow or one pinned photo |
| `current`, `current.png` | what is on the panel (its time is the slideshow's clock), and its picture |
| `renders/` | stored renders, one per photo |
| `thumbs/` | the web page's thumbnails, one per photo |
| `rotations`, `seen` | per-photo rotation; photos shown in this pass |
| `progress`, `timings` | the running draw's step, and how long each step took last time |
| `lock` | held while a draw talks to the panel |

For trying things on the hardware: `BLOT_COMMAND_DELAY_MS=300` brings back the old wait before each
command, `BLOT_PANEL_TRACE=1` logs the BUSY line around every command.

## Tests and speed checks

`make test` runs the unit tests: EXIF orientation, and resize, rotation, blur, dither, the turned
decode and the PNG writer and reader, each against a plain one-pixel-at-a-time version.
`CXXFLAGS=-DBLOT_NO_NEON make test` runs them with the plain loops in place of the NEON ones.

`perf.toml` (for `perfgate`) and `tests/perf/` measure a draw on the Pi itself: wall time, CPU time
and peak memory, and `tests/perf/pi.sh parity` proves every preview and thumbnail still has the
pixels recorded in `tests/perf/golden.txt`. It needs two photos of your own in `tests/perf/inputs/`.

## License

MIT — see [LICENSE](LICENSE).

## Credits

The panel driver in `src/panel.cpp` is a port of Pimoroni's
[inky](https://github.com/pimoroni/inky) `inky_el133uf1.py` (MIT).
