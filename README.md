﻿# Sonix Player

> [!Note]
> Huge thanks for Jepl4r/M4ttia for being the one to start this project!

A replacement player for the **HiBy R3 Pro II** and the **HiBy R1**, written on
LVGL.

Everything it can do is in **[FEATURES.md](FEATURES.md)**.

## Install

1. Download the firmware for your player from the
   **[latest release](https://github.com/Tartarus6/sonix-player/releases/latest)**:
   `r3proii.upt` for the R3 Pro II, `r1.upt` for the R1. **Never the other
   one**: the update does not check which player it is given.
2. Charge the player **above 30%**.
3. Copy the `.upt` file to the **root of the microSD card** and put the card
   in the player.
4. Start the update:
   - **from the stock firmware** - use its firmware update from the microSD
     card.
   - **from Sonix Player** - Settings > System > Update firmware > From SD
     card.
5. Let it flash: it says "Upgrading...", then "Succeeded", and reboots by
   itself.

Once Sonix Player is installed, later versions can be installed straight from
the player: Settings > System > Update firmware > Via internet downloads the
right file from the latest release by itself.

> **Going back to the stock firmware:** flash the original firmware from
> HiBy's website the same way.

---

## Supported players

One binary runs on both. It reads which player it is on from
`system-info.json` at startup, and the firmware packer writes a different one
into each image.

| | HiBy R3 Pro II | HiBy R1 |
|---|---|---|
| panel | 480x720 | 480x800 |
| DAC | two Cirrus Logic CS43198 | one Cirrus Logic CS43131 |
| headphone outputs | 3.5 mm, 4.4 mm balanced | 3.5 mm |
| DAC controls | digital filters, DRE, NOS | digital filters, NOS |
| touch | Goodix gt9xx, open-source driver, five fingers | Hynitron CST8xx, open-source driver, two fingers |
| charger | MP2731 | the AXP2101 PMIC |
| kernel | 6.6, see [sonix-kernel-6.6](https://github.com/edlf/sonix-kernel-6.6) | the same |
| double tap to wake | yes | no |
| buttons | volume on the left flank, playback on the right | all on the right flank, one skip key |
| firmware image | `r3proii.upt` | `r1.upt` |

Each player only looks for its own image, and never offers the other's: the
recovery system does not check what it is given.

There are two builds from one tree:

| | binary | runs on |
|---|---|---|
| **host** | `sonix_player_host` | your PC, in an SDL window |
| **target** | `sonix_player` | the device |

---

## Building for the host

The simulator draws the real interface in an SDL window, using the same source
as the device. Most work happens here.

### What you need

Compiler, make, git, and four libraries.

**Fedora**

```bash
sudo dnf install gcc gcc-c++ make git pkgconf-pkg-config \
                 SDL2-devel freetype-devel opusfile-devel \
                 wavpack-devel alsa-lib-devel
```

**Debian / Ubuntu**

```bash
sudo apt install build-essential git pkg-config \
                 libsdl2-dev libfreetype-dev libopusfile-dev \
                 libwavpack-dev libasound2-dev libssl-dev \
                 libfdk-aac-dev libsndfile1-dev zlib1g-dev libsqlite3-dev
```

`libfdk-aac-dev` is in Debian's `non-free` component (Ubuntu: `multiverse`).

**Arch**

```bash
sudo pacman -S base-devel git sdl2 freetype2 opusfile wavpack alsa-lib openssl \
                libfdk-aac libsndfile zlib sqlite
```

`opusfile` pulls in `opus` and `libogg` by itself.

### Build

```bash
make host -j$(nproc)
```

### Resources

The player reads its language files, its streaming keys and some of its gui assets
from a resource tree:

```
sonix_player_host
usr/
└── resource/
    └── sonix/
        ├── language/                    the .ini files, one per language (from assets/common/)
        ├── components/
        │   ├── streaming-keys.bin       Tidal / Qobuz / Podcast Index / Last.fm keys, sealed - see "Streaming keys" below.
        │   └── system-info.json         its device-name picks the player the simulator plays
        ├── fonts/                       the interface faces
        └── gui/                         some of the .png assets the UI loads at runtime - the rest are inside the binary.
```

The easiest way to get one is to copy `usr/resource/` out of
`sonix-packer/assets/R3PII/` or `sonix-packer/assets/R1/` into `usr/resource/`
next to `sonix_player_host`, then `usr/resource/` out of `sonix-packer/assets/common/`
on top of it: the fonts, the images and the `system-info.json` of that player
come from the first, the language files, which both players share, from the
second.

Without the language files the interface draws raw tags instead of words, and says so on the first line of the log. Without `streaming-keys.bin` everything works except Tidal, Qobuz, Podcast Index, and Last.fm. The simulator also reads a plain `streaming-keys.ini` in the same folder.

Fonts are looked for in `usr/resource/sonix/fonts` first and fall back to
`assets/fonts` in the repo, so a tree without a resource folder still has text.

### Run

```bash
./sonix_player_host
```

The window is the panel of the player named in `system-info.json`: 480x720 for
the R3 Pro II, 480x800 for the R1, and 480x720 when the file is missing. The
mouse is the finger, and dragging scrolls.

`SONIX_PANEL=480x800` opens the window at a given size whatever the file says.
The rest of the model (buttons, DAC, update file) still follows the file.

The folder that stands in for the memory card is the **documents folder**,
found from the desktop's own XDG setting. Point it elsewhere with:

```bash
SONIX_SD_ROOT=/path/to/a/card ./sonix_player_host
```

Music goes in there, and so does everything the player writes: the index, the
cover cache, the playlists.

### Keyboard

The device's buttons are on the keyboard:

| key | R3 Pro II | R1 |
|---|---|---|
| `p` | power — a tap toggles the screen, held opens the power menu | same |
| `u` | volume up | same |
| `i` | volume down | same |
| `b` | previous track | the skip key: next track |
| `n` | play / pause | same |
| `m` | next track | previous track (no such key on the R1) |


### Other environment variables

| variable | what it does |
|---|---|
| `SONIX_SD_ROOT` | the folder standing in for the card |
| `SONIX_PANEL` | the window size, e.g. `480x800` |
| `SONIX_CONFIG` | where the settings file lives |
| `SONIX_EBOOK_CONFIG` | the ebook reader's own settings file |
| `SONIX_LANG_DIR` | the language directory, instead of the resource tree |
| `SONIX_LOG` | write the log to a file |
| `SONIX_BATTERY_CAPACITY`, `SONIX_BATTERY_STATUS` | two files to fake a battery |
| `SONIX_NO_MOUNT` | leave the host's own system alone |
| `SONIX_GBDB_DIR` | where the Game Boy ROM databases are read from |
| `SONIX_AIRPODS_FAKE` | a pair of AirPods to show without any Bluetooth: model, three battery levels and the noise mode |


## Building for the device

The player, the firmware's root fs and everything else on it are built from
source by [Buildroot](https://buildroot.org), in
[sonix-tree](https://github.com/edlf/sonix-tree), which has this repository as
a submodule. Its Buildroot tree (`buildroot/` there) has a package for the
player, `sonix-player`, that builds this folder with Buildroot's cross
compiler (gcc, glibc) and against the root fs's own FreeType, opusfile,
wavpack and ALSA. From sonix-tree:

```bash
./build_rootfs.sh                        # the root fs, with sonix_player, sonix_launch, sonix_logo and sonix_webcgi in it
./build_rootfs.sh sonix-player-rebuild   # the player again, after a change here
```

The first run builds the toolchain and takes an hour or more. The unstripped
player, for `addr2line` and `gdb` on a crash log, is left in
`output/rootfs/sonix_player_debug`.

`make target` here works too, given a Buildroot output's compiler and
pkg-config: `CROSS_CC`, `CROSS_CXX`, `CROSS_STRIP` and `PKG_CONFIG_TARGET`
(see the Makefile).

### sonix_launch

A 2 KB static binary with no libc (`launcher/sonix_launch.c`). The launcher
script execs it, and it runs the player as its child and does `sleep 1; reboot`
when the player exits - what the rest of the script would do, without a shell
sitting in memory for the whole session.

### Persistent dev build from microSD

The purpose is for speeding up development, by avoiding the need to constantly
repack and reinstall firmwares in order to test each change (while allowing
the change to persist past reboots).

With the switch on, every boot mounts the card, copies that file to
`/tmp/sonix_player`, unmounts the card, and runs the copy through
`sonix_launch` instead of the firmware binary. A patched build stays in place
across reboots, and a completely custom one can be tried without flashing.

#### To enable it:
Unlock Developer options first (in About, tap **Build number** five times).
Then switch on **Run dev build from microSD** in Settings > Developer options.
The switch creates the flag file `/usr/data/copy-from-sd0`; switching it off
removes the file. Copy a binary to the root of a FAT32 microSD card named
`sonix_player` and reboot.

With the switch off, the card is not mounted at all. With no `sonix_player`
file on the card, the firmware binary runs as usual. Switching the setting off
reverts back to the installed `sonix_player`; turning Developer options off
disarms the override as well, even if the flag file is still present. Youg can
also remove or rename the file to revert - no reflash and no recovery mode
needed.

Any binary named `sonix_player` at the root of the SD card is accepted; nothing
inspects its size or format. If one fails to run, remove the file from the card
and the device boots normally again. Works on both the R1 and the R3 Pro II.


## Creating the firmware image

sonix-tree's `pack_firmware.sh` runs the packer in `sonix-packer/`, with
everything it needs next to it:

```
sonix-packer/
├── sonix_firmware_packer.sh
├── r3proii_original.upt     the stock firmware of the R3 Pro II, from HiBy
├── r1_original.upt          the stock firmware of the R1, from HiBy
├── sonix_player             from the root fs Buildroot built
├── sonix_launch             the same
├── sonix_logo               the same
├── kernel/                  xImage-<model>: the 6.6 kernel
└── assets/
    ├── common/              the overlay both models get: the scripts and their configuration
    ├── R3PII/               the overlay for the R3 Pro II
    └── R1/                  the overlay for the R1
```

The image's root fs is Buildroot's (`--base-rootfs`). The stock firmware is
only read: the files of it that are HiBy's and have no source are copied onto
that root fs - the radios' firmware and nvram files (`STOCK_FILES` in the
script) and the R3 Pro II's HBC3000 configuration - and nothing else of it
goes into the image. The Wi-Fi transfer page is the player's own
(`web/build/index.html`), installed with it by Buildroot. The start scripts and the shell
scripts the player runs are the root fs's own (sonix-tree's
`buildroot/board/hiby/rootfs-overlay`) and the assets'. It builds one image
for each stock firmware it finds.

`assets/common/` is copied in first and the model's own folder on top of it,
so a file a model needs to differ goes in that model's folder and wins over
the common one. The scripts and their configuration are shared:

```
assets/common/
├── etc/
│   ├── init.d/                      the changed start scripts: boot logo, zram, the user data partition, Wi-Fi, Bluetooth
│   ├── dbus-1/                      sonix-player.conf, the D-Bus policy that lets the player talk to the Bluetooth stack
│   └── ssl/                         cert.pem, the certificate list for HTTPS
└── usr/
    └── bin/                         wlbt-wifi, the launcher script, the Wi-Fi and AirPlay scripts
```

An overlay mirrors the rootfs from its root, so a file goes to the path it has
inside the folder. That is how the resource tree gets installed:

```
assets/common/usr/resource/sonix/
└── language/                        the .ini files, one per language, shared by both players

assets/R3PII/                           (and assets/R1/, the same shape)
├── etc/
│   └── boot-logo/                   the default boot logo as two masks at the panel's size, drawn in the theme's and accent's colours (tools/bootlogo/make_masks.py)
└── usr/
    └── resource/
        └── sonix/
            ├── components/
            │   ├── streaming-keys.bin   Tidal / Qobuz / Podcast Index / Last.fm keys, sealed - see "Streaming keys" below.
            │   ├── system-info.json     required: names the player, and the packer writes to it
            │   └── GB*-Database.dat     the Game Boy ROM databases
            ├── fonts/               default.otf, bold.otf, then fallback (MiSans, common Chinese characters only), japanese,
            │                        korean, thai, arabic and hebrew .otf, each with a -bold
            └── gui/                 some of the .png assets the UI loads at runtime (Flappy Bird, the remap pictures,
                                     the donation QR codes) - the rest are inside the binary.
```

The player uses some translated strings as printf formats, so a translation
whose `%` placeholders differ from the English one reads the wrong arguments.
After changing a language file:

```bash
python3 sonix-player/tools/check_lang_formats.py
```

It compares every key of every language file with `English.ini`, and exits 1
on a mismatch.

The language files are shared, so a string must not name something that differs
between the players. The screen size, for one, is a `%d` the player fills in
(`screensaver_empty_note`).

No programs or libraries: Buildroot builds them all, as packages in
sonix-tree's `buildroot/`. Some carry our changes, which live here in
`sonix-player/tools/system-programs/`:

| | replaces | built from |
|---|---|---|
| `dmrd` (DLNA renderer) | HiBy's closed gmediarender build | gmrender-resurrect 0.3.1, with an output to the player (`tools/system-programs/gmrender/`) |
| `shairport` (AirPlay) | HiBy's closed Shairport build | Shairport 1.x, with an output to the player (`tools/system-programs/shairport/`) |
| `bt_uart_setup` (R1, AIC8800 UART setup) | AIC's closed `bt_test` | `tools/system-programs/bt_uart_setup/`: only the `-s uart` setup the player runs before `hciattach` |

The kernel modules are the 6.6 kernel's, with its own `module_driver/`
scripts (`kernel/module_drivers/userspace/` in sonix-tree): `pack_firmware.sh`
puts them in `assets/<model>/module_driver/`.

`system-info.json` has to be there, and its `device-name` has to be the model
the folder is for: `HiBy R3 Pro II` in `R3PII/`, `HiBy R1` in `R1/`. The packer
checks it, writes the build stamp into the `build_version` key, and stops if
either is wrong. An image carrying the other player's name would offer that
player's update to a device that cannot survive it.

### Streaming keys

Tidal, Qobuz, Podcast Index and Last.fm need application keys, and they are
not in this repository: you must provide your own. For Last.fm, get an API
account from last.fm/api and sign in from Music settings by scanning the QR
code shown on the player with your phone, then press Done on the player; only
the session key is kept on the device. They go into the image sealed, so that
unpacking it does not hand them out as a text file.

The Sonix release `.upt` files *do* include these keys built in. You only need
to provide your own if you're building it yourself.

1. Copy `sonix-player/streaming-keys.ini.example` to
   `sonix-player/streaming-keys.ini` and fill it in.
2. Seal it into both assets trees:
   ```bash
   cd sonix-player
   python3 tools/seal_streamkeys.py seal
   ```
   The first run creates `streaming-keys.key`, the key that seals them. Keep
   it: every later `seal` reuses it.
3. Build the player (`./build_rootfs.sh sonix-player-rebuild` in sonix-tree).
   The Makefile compiles the key into it, so only this build opens the
   `streaming-keys.bin` sealed with it. A new key means a new build.

`streaming-keys.ini`, `streaming-keys.key` and `streaming-keys.bin` are all
ignored by git. The packer leaves out a `streaming-keys.ini` found in the
assets and says so. `python3 tools/seal_streamkeys.py open <file>` prints what
a `.bin` holds.

This keeps the keys out of plain sight, not out of reach: the key is inside
`sonix_player`, and whoever takes the binary apart can get them back.

### What it needs installed

```bash
# Debian / Ubuntu
sudo apt install p7zip-full squashfs-tools genisoimage

# Fedora
sudo dnf install p7zip squashfs-tools genisoimage
```

perl as well, which most Linux systems already have: it reads the stock
`sa_sound_hbc3000.ko` (see step 2).

### Build

From sonix-tree, with HiBy's firmware in its `original_firmware/`:

```bash
./pack_firmware.sh         # both players
./pack_firmware.sh r1      # only the ones named
```

It runs through without asking anything, once for each model:

1. unpacks the `.upt` and the stock root fs in it
2. unpacks Buildroot's root fs and copies the stock firmware's own files onto
   it (`STOCK_FILES`); for the R3 Pro II, also the HBC3000's FPGA
   configuration, read out of the stock `sa_sound_hbc3000.ko` into
   `lib/firmware/hbc3000.fw`, where the open driver loads it from (it is
   HiBy's, so it is not in the assets)
3. installs `usr/bin/sonix_player` and checks that the root fs's
   `etc/init.d/S92_03_start_music_player` starts `usr/bin/sonix_player.sh`
   (which the assets bring)
4. copies `assets/common/`, then `assets/<model>/`, over the rootfs, installs `usr/bin/sonix_launch`
   and checks that the launcher script execs it
5. checks the `device-name` in `system-info.json` and writes the build stamp
   into it
6. repacks the squashfs, splits it and the kernel into 512 KB chunks and
   rebuilds the md5 chains the recovery kernel checks
7. writes `r3proii.upt` or `r1.upt`

`kernel/xImage-<model>` is required and replaces the stock kernel: it may not
be bigger than the kernel partition, and its size and md5 go into `ota_update.in`.

### Patches

They go in **before** the repack, and the easiest way is through
the overlay - any other file need to be in the respective folder mirroring the rootfs structure.

### Flashing

1. Copy the image for your player to the **root of the microSD card**:
   `r3proii.upt` for the R3 Pro II, `r1.upt` for the R1. Never the other one.
2. Insert the SD card into the player.
3. Start the update:
   - **from the stock firmware** - use its firmware update from the microSD
     card.
   - **from Sonix Player** - Settings > System > Update firmware > From SD
     card. *Via internet* downloads the right image from the latest release by
     itself.
4. Let it flash - it will say "Upgrading..." then "Succeeded" and reboot by itself.

> It is recommended to **charge above 30%** first. 
**Recovery from a failed flash:** If something goes wrong, you can always restore by flashing the original stock firmware from HiBy's website using the same procedure.


## Generated files

A few files in the tree are produced by a script and committed, so an ordinary
build needs no Python at all. Re-run the script only when its input changes.

| generated | from | script |
|---|---|---|
| `src/gui/shell/icons.c`, `icons.h` | `assets/icons/*.svg`, `*.png` | `tools/svg_to_lvgl.py` |
| `web/build/index.html` (installed as `/usr/share/web/index.html`), `src/system/net/webstrings.h` | `web/index.html`, `web/icons`, `web/img` | `tools/build_webpage.py` |
| `src/system/device/tzrules.c` | the system's tzdata (`/usr/share/zoneinfo`) | `tools/tz_rules.py` |
| `ZAP_POINTS` in `src/system/device/chargescreen.c` | `assets/icons/zap-device-off.svg` | `tools/charge_zap.py` prints the table, to paste in |
| `src/system/input/jpdict_data.c`, `jpdict_data.h` | the default dictionary of `lv_ime_jp_lite.c` | `tools/gen_jpdict.py` |
| `../sonix-packer/assets/*/etc/boot-logo/accent.pgm`, `text.pgm` | `tools/bootlogo/hiby.png`, `wave.svg`, `fonts/` (Inter) | `tools/bootlogo/make_masks.py` (needs Pillow and cairosvg) |
| `assets/fonts/fallback.otf`, `fallback-bold.otf` (and the copies in `../sonix-packer/assets/*/usr/resource/sonix/fonts/`) | MiSans Regular and Bold | `tools/subset_fallback.py` keeps the common Chinese and Japanese characters (needs fontTools) |

```bash
pip install cairosvg pillow
python3 tools/svg_to_lvgl.py

python3 tools/build_webpage.py

python3 tools/tz_rules.py > src/system/device/tzrules.c

python3 tools/charge_zap.py

python3 tools/gen_jpdict.py path/to/lv_ime_jp_lite.c
```

The Japanese dictionary is the default one of `lv_ime_jp_lite.c`
(https://github.com/fukuen/lvgl, a fork of LVGL with the Japanese IME added), which
includes SKK-JISYO.S (https://github.com/skk-dev). The notices at the top of
`lv_ime_jp_lite.c`, which give both under the GNU General Public License version 3,
are copied into `jpdict_data.c` as they are, and the script records the exact
upstream there.


## Source code tree

```
sonix-player/
│
├── .github/                         the issue forms, and the workflow that checks bug reports for a log
│
├── sonix-packer/
│   ├── assets/
│   │   ├── R3PII/                   the R3 Pro II overlay
│   │   │   ├── etc/                 boot logo masks (480x720), start scripts, D-Bus policy, cert.pem
│   │   │   └── usr/                 scripts, resources required by Sonix Player
│   │   └── R1/                      the R1 overlay
│   │       ├── etc/                 boot logo masks (480x800), start scripts, D-Bus policy, cert.pem
│   │       └── usr/                 scripts, resources required by Sonix Player
│   │
│   └── sonix_firmware_packer.sh     
│
│
├── sonix-player/                    
│   ├── assets/                      
│   │   ├── gui/                     some of the .png assets the UI loads at runtime - the rest are inside the binary.
│   │   ├── fonts/                   the faces: default, bold, Japanese, etc.
│   │   └── icons/                   237 SVGs and PNGs, baked into src/gui/shell/icons.c
│   │   
│   │
│   ├── launcher/                    sonix_launch.c: runs the player, reboots when it exits
│   │
│   ├── src/
│   │   ├── gb/                      Gearboy, upstream and untouched
│   │   │   ├── core/                78 files: the emulator itself
│   │   │   └── miniz/               CRC32 (zlib) and a zip reader that reads nothing
│   │   │
│   │   ├── gui/                     
│   │   │   ├── audio/               EQ, PEQ, AutoEq, MSEB, the DAC page and the metronome
│   │   │   ├── bluetooth/           pairing, codec, AirPods, receiver mode
│   │   │   ├── ebook/               EPUB reader: pages, shelf, bar, bookmarks, themes
│   │   │   ├── flappybird/          the game and its sounds
│   │   │   ├── fonts/               the lv_font_t objects FreeType fills in at startup
│   │   │   ├── gearboy/             game list, screen and button pad
│   │   │   ├── library/             browser, media lists, playlists, search, audiobooks, library scan,
│   │   │   │                        file manager, picture and text viewer
│   │   │   ├── nowplaying/          player screen, cover art, cover flow, waveform, queue, chapters,
│   │   │   │                        lyrics search
│   │   │   ├── settings/            18 files, one page each
│   │   │   ├── shell/               28 files: theme, screen switcher, status bar, control centre,
│   │   │   │                        keyboard, popups, toasts, settings rows, first start, icons.c
│   │   │   ├── streaming/           Tidal, Qobuz, podcast and radio pages, OPML import
│   │   │   └── wireless/            Wi-Fi, file transfer, AirPlay, DLNA, SonixLink
│   │   │
│   │   ├── system/                  
│   │   │   ├── audio/               ALSA, volume, filter chain, USB audio, headset
│   │   │   ├── bluetooth/           the whole stack, run by the player and not by the firmware
│   │   │   ├── core/                config, language, logging, paths, utils, crash guard
│   │   │   ├── decode/              one file per format, plus the dispatcher and CUE handling
│   │   │   ├── device/              power, screen (display.c), buttons, USB, storage, ADB, firmware and online
│   │   │   │                        updates, LED, clock and time zones, boot logo, charging screen
│   │   │   ├── ebook/               EPUB parsing: zip, XML, XHTML, CSS, OPF, arenas
│   │   │   ├── gearboy/             the emulator's glue: input, ROM database, save states
│   │   │   ├── image/               JPEG and PNG decoder
│   │   │   ├── input/               key mapping, keyboard layouts, Japanese kana and kanji input
│   │   │   ├── lastfm/              last.fm scrobbling
│   │   │   ├── library/             index, tag reading, cover art, playlists, audiobooks, lyrics and
│   │   │   │                        LRCLIB, play counts
│   │   │   ├── listenbrainz/        ListenBrainz scrobbling
│   │   │   ├── net/                 HTTP, TLS, HLS, mDNS, transfer page
│   │   │   ├── playback/            queue, play history, device state, audiobooks, sleep timers
│   │   │   ├── remote/              AirPlay, DLNA, SonixLink
│   │   │   └── streaming/           Tidal, Qobuz, radio and podcast clients, downloads, OPML, caches
│   │   │
│   │   └── main.c                   entry point: the startup order and the main loop
│   │
│   ├── tools/                       generators, seal_streamkeys.py, check_lang_formats.py, and system-programs/, our changes
│   │                                to the programs Buildroot builds for the player (dmrd, shairport,
│   │                                bt_uart_setup)
│   │
│   ├── web/                         Wi-Fi transfer page: web/build/index.html, the page the image serves
│   │   ├── icons/                   26 Lucide glyphs, inlined as <symbol>
│   │   ├── img/                     favicon-web.png, logo-web.png
│   │   └── index.html               the template
│   │
│   ├── webcgi/                      sonix_webcgi.c: the transfer page's CGI programs (list, upload, ...)
│   │
│   ├── generate_compile_commands.py 
│   ├── lv_conf.h                    
│   └── Makefile                     
│
├── FEATURES.md                      
├── LICENSE                          
└── README.md
```



## Special thanks to:
[@Tartarus6](https://github.com/Tartarus6)

[@noisetta](https://github.com/noisetta)

[@endgame47](https://github.com/endgame47)

[@hkhrithik007](https://github.com/hkhrithik007)

and all the members of this fantastic community!!
