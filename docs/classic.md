# Classic: Palm OS applications

MotionApps' Classic ran Palm OS 5 applications on webOS. Its engine is Palm OS
itself, built as ARM Linux libraries (`libMA_*.so`) with a ROM image beside
them; the part webOS users saw was a browser plugin for the old WebKit, which
LuneOS cannot load. `src/classic` is a new front end for the same, unmodified
engine: an SDL2 program for a Wayland card, started by `pdk-run` like any
other PDK app (`"type": "pdk"`, id `org.webosports.app.classic`).

## The engine is not in this repository

The engine, the ROM and the icon are MotionApps' and Palm's, and not under
this repository's licence. `make classic-ipk` takes them from
`CLASSIC_ENGINE` (default `apps/classic/engine`, ignored by git):

```
engine/lib/libMA_*.so          the 28 libraries of Classic's /usr/lib
engine/palmos/rom0/ROM.bin     its /usr/lib/palmos/rom0/ROM.bin
engine/icon.png                icon_full.png of com.motionapps.app.classic
```

`MAPartsAdapter.so` (the browser plugin) and `PalmClassic` are not needed.
https://github.com/webOS-ports/classic-engine holds exactly these files:

```sh
git clone https://github.com/webOS-ports/classic-engine apps/classic/engine
```

```sh
make classic-ipk          # build/org.webosports.app.classic_<version>_all.ipk
```

SDL2's headers come from the build host (`SDL2_INC`), as the sysroot has
none, and `wayland-scanner` is needed for `text.xml`.

## Getting it onto a device

An image does not carry Classic. Like the PDK runtime, it carries a small
installer, and First Use offers "Palm OS apps" under *Proprietary*
(`enableLegacyClassic`). On Wi-Fi the download starts without asking; on
mobile data `extras-confirm` asks once, in one prompt for every proprietary
extra chosen. Once confirmed, the installer downloads the package `make
classic-ipk` built (a release asset of classic-engine, pinned by size and
SHA-256 in the recipe's `/etc/classic/sources.conf`), and hands it to
appinstalld, so Classic is an app the owner can remove like any other.

- `tools/installer/classic-install`: waits for the shared confirmation, then
  installs, showing the progress dashboard and the toasts, as in `pdk-install`.
  The one download prompt is `extras-confirm`'s, not this installer's.
- `tools/installer/classic-setup`: fetches, checks and installs; only
  Python's standard library.
- `classic-install-ifenabled`, `classic-install.path`,
  `classic-install.service`: run it when the preference changes, after each run
  of `pdk-install.service`, and at each online boot.

Classic is a PDK app, so the installer waits until `/opt/pdk/pdk-run` is
there. `tests/test_classic_install.py` covers the installer with a stand-in
for `luna-send`.

## How it fits together

`host.c` is the card; the engine is a child process (`engine.c`) that calls
the engine's `PartsMain(0, 0)`. They share:

| | |
|---|---|
| screen | 320x320 RGB565. The engine asks for a SysV segment; `shmget`/`shmat` are answered with a mapping made before the fork |
| `mafb` | FIFO, a byte from the engine for each change to the screen |
| `mactrl` | FIFO to the engine, four int16: `{1, chr, keycode, modifiers}` a character, `{2, 0, x, y}` pen down, `{4, 0, x, y}` pen moved, `{3, 0, x, y}` pen up |
| `makbd` | FIFO to the engine, Linux `input_event`s (unused: characters go through `mactrl`) |
| `macert` | FIFO from the engine, application names while it starts |

The engine expects all of this in `/tmp`, its ROM in `/usr/lib/palmos` and
its storage in `/var/lib/palmos`. `engine.c` defines the C library calls it
makes with paths (`open`, `fopen`, `opendir`, `mkfifo`, `__xstat`, ...) in
the executable, which is linked `-rdynamic`, and sends each path to its
place (`classic_path` in `classic_util.c`):

| the engine's path | where it is |
|---|---|
| `/usr/lib/palmos` | `engine/palmos` in the app |
| `/var/lib/palmos` | `/media/internal/palmos` (`PALM_CLASSIC_DATA`) |
| `/var/lib/palmos/slot0`, the card | `/media/internal/ClassicApps` (`PALM_CLASSIC_CARD`) |
| `/tmp`, `/var/lib/palmos/tmp` | a folder of its own under `XDG_RUNTIME_DIR` |

Applications (`.prc`) put in `ClassicApps/Install` are installed at the
next start, and the file is then gone from that folder.

## What the engine needed

- **Instruction cache.** The engine writes small pieces of ARM code for calls
  between Palm OS and the libraries, and runs them without flushing the
  instruction cache (its `HALInvalidateICache` is empty). On the BraX3 about
  3 starts in 100 jumped into stale code. `mprotect` is wrapped and flushes
  what it makes executable: 160 starts of 160 after that.
- **Saving.** Palm OS writes an application's databases when the application
  is left, not as you type. The card sends Home when it loses focus and before
  it stops the engine, as the original pressed the launcher key; so coming
  back to the card finds Palm OS in its launcher. The power key (0x208) also
  writes, but the engine then redraws forever at full CPU.
- **Closing.** SAM closes an app with SIGTERM to every process of it. The
  engine ignores it; the card saves, waits until no database has been written
  for half a second, then stops the engine with SIGUSR1.
- **`libMA_Phone.so`.** The ROM asks for it, it does not load here (why has
  not been looked into), and the engine then calls `dlclose(NULL)`. That call
  is answered here.
- **Luna bus.** The engine's `LSCall`s are made with `luna-send`; alarm
  timeouts for `com.palm.power` go to `com.palm.sleep`.
- **Alarms.** An alarm set in Palm OS is a timeout at sleepd that launches
  this app 45 seconds before its time, so that a closed Classic is running
  when it is due. SAM starts a native app that is already running by closing
  it first, unless the app registered (`registerApp`): then the launch is
  an event on that call and the card is only brought forward. The card
  registers by leaving `luna-send -i -a <id> .../registerApp` running;
  without it Palm OS restarted under whatever was open, 45 seconds before
  each alarm.
- **Sound.** The engine plays through PulseAudio by itself (client
  `PalmClassic`), and keeps its stream corked until an application plays
  something. The alarm sound is a system sound it asks audiod for.
- **SDL2** needs an OpenGL ES 2 context and the `opengles2` renderer on this
  sysroot.
- **Keyboard.** LuneOS's on-screen keyboard speaks webOS's `text_model`
  protocol (`text.xml`, from webos-wayland-extensions), not the
  `zwp_text_input_v3` SDL2 knows; `osk.c` is a client for it on SDL's
  display. Text is converted to Palm OS's Windows-1252.

## The card

Palm OS's screen is scaled by a whole number where it fits, with the buttons
(Home, Menu, Find, keyboard, and hard keys 1 to 4) below it on a tall card and
beside it on a square or wide one. Of the hard keys, 2 is the Calendar and 4
the launcher in this ROM; all four can be assigned in Palm OS's Prefs.

## Tests

- `tests/test_classic_util.c` (in `make test`): paths, the Luna mapping,
  layout, pen, buttons, text and scaling.
- `make test-classic-host` (in `make test` where the build machine has SDL2
  and libwayland-client): the host itself, built for the build machine and
  run without a display against `tests/classic_fake_engine.c`, a stand-in
  that uses the host as the engine does, with `tests/classic_poke.c` pushing
  the owner's touches and keys. It checks what the engine was sent, that
  the card's files were imported, that what was typed is saved when the
  card is left and when the app is closed, and the registration with SAM
  (`tests/classic_fake_luna_send.sh` stands in for `luna-send`). `CLASSIC_SAN` and `CLASSIC_WRAP`
  run it under the sanitizers and valgrind:

  ```sh
  make test-classic-host CLASSIC_SAN="-fsanitize=address,undefined"
  make test-classic-host CLASSIC_SAN=-fsanitize=thread
  make test-classic-host CLASSIC_WRAP="valgrind --error-exitcode=9 --trace-children=yes -q"
  ```
- `tests/test_classic_install.py`: the installer.

## Tested

BraX3 and Q25: start, touch, the buttons, the on-screen keyboard, a memo kept
across closing the card.

BraX3 only:

- Installing: `pilotmines.prc` and `bod2.prc` put in `ClassicApps/Install`
  were in the launcher after the next start, and run.
- Sound: Bike or Die's music was recorded from the output's monitor.
- Alarms, set in World Clock: with Classic open the alert came up at its
  time with Palm OS's processes unchanged; with Classic closed it was
  started 45 seconds before and the alarm sound was recorded at its time.

Not tested: a hardware keyboard on the BraX3, other devices.
