# Running applications

## The launcher

Everything a PDK app needs that differs from a normal native app is set by
`tools/pdk-run`, installed on the target as `/opt/pdk/pdk-run`:

```sh
pdk-run <app-dir> <main-binary-relative-to-app-dir> [args...]
```

On a LuneOS device SAM starts every app whose `appinfo.json` says `"type":
"pdk"` or `"game"` through it (the path is SAM's `PdkRunnerPath` setting).
`pdk-hybridd` starts the plugins of hybrid web apps the same way
([hybrid.md](hybrid.md)).

In order, it:

1. sources `<app-dir>/pdk.env` with `set -a`, so per-app overrides are exported
2. creates the `/vfs` jail symlink if the app ships a `vfs/` directory
3. resolves a shell-script main that only `exec`s an ELF beside it (EA's
   Worms `start.sh`) to that ELF, since the armel loader cannot run a script
4. `cd`s to the binary's own directory: games load assets relative to cwd
5. drops SAM's own keys from the launch-parameter JSON in `argv[1]`, which
   titles would otherwise read as theirs
6. takes the screen size from the connected DRM panel (1024×768 if none),
   and picks GL: Mesa 26 from `usr/lib/mesa26` when the sysroot has it,
   else the GPU through the sysroot's Mesa where there is a render node,
   else llvmpipe
7. runs the title in one of two ways:
   * **natively** on ARMv7, and on arm64 when the kernel runs 32-bit code
     (it probes the 32-bit loader rather than trusting `uname -m`). If
     `/lib/ld-linux.so.3` is the sysroot's loader it `exec`s the binary
     itself; otherwise it runs it as `ld-linux.so.3 --library-path ... ./game`,
     with `libselfexe.so` preloaded so `/proc/self/exe` still names the game.
     `libvfpvec.so` is preloaded too; it runs VFP short-vector routines in
     software only where the CPU dropped short vectors (ARMv8 cores).
   * **under `qemu-arm -L <sysroot>`** everywhere else (the x86-64 emulator,
     a workstation), or when `PDK_QEMU=1`.

`set -a` matters. `qemu-arm` only forwards the *real* environment, so a shell
variable that is set but not exported never reaches the guest.

## Installing applications

On a device, install the IPK like any other app: through `appinstalld`
(Preware, or `luna-send` to
`com.webos.appInstallService/install`). `appinstalld` sets the executable bits
webOS IPKs declare in `package.properties` and runs the package's
post-install script. Nothing about the package is rewritten.

For development without an image that has the runtime, there is still

```sh
tools/install-games.sh <target-host> <ipk-or-directory>...
```

which unpacks over ssh, restores the executable bit, and rewrites
`appinfo.json` to `"type": "native"` with a `pdk-launch` wrapper as main.
That rewrite dates from before SAM learned `"pdk"`/`"game"`. The script
writes to the filesystem directly and **bypasses `appinstalld` entirely**, so it
validates nothing about the install service, and `sam` needs a restart to
notice what it installed.

Two traps if you unpack by hand instead:

* **webOS IPKs set the executable bit through `package.properties`
  (`filemode.755`), not through tar metadata.** Extract one by hand and the main
  binary lands as `0644`, so the app never starts.
* Apps go to **`/usr/palm/applications`**, not
  `/media/cryptofs/apps/usr/palm/applications`.

## Running by hand

On an x86 development workstation, against your own Wayland compositor — much
faster to iterate than the VM:

```sh
qemu-arm-static -L $SYSROOT \
    -E LD_LIBRARY_PATH=/lib:/usr/lib \
    -E XDG_RUNTIME_DIR=/run/user/1000 -E WAYLAND_DISPLAY=wayland-0 \
    -E SDL_VIDEODRIVER=wayland \
    -E PDL_DEBUG=1 -E PDK_SHIM_DEBUG=1 \
    ./thegame
```

Any compositor that offers `xdg_wm_base` works: GNOME, KDE, and
luna-surfacemanager since it advertises it (see
[architecture.md](architecture.md#the-wayland-shell-was-a-pin-now-fixed)).
The jail can live inside the sysroot rather than at `/`, needing no root, because
qemu-user tries `<sysroot>/<path>` before `<path>`:

```sh
ln -sfn /path/to/app/vfs sysroot/vfs
```

## Per-app overrides: `pdk.env`

`pdk-run` sources `<app-dir>/pdk.env`, a plain `KEY=value` file. This exists
because a few behaviours are genuinely per-engine and there is no global default
that is right for everyone.

**Resize handling.** Most titles were written for a fixed fullscreen device and
mishandle `SDL_VIDEORESIZE`, so the shim drops those events by default — Monopoly,
Tiger Woods and Bubble Bash all need that. But Haxe/NME re-sets the video mode
about eleven times a second as normal operation (782 calls in 70 s, quite happily)
and breaks when its resize events disappear. So the three Make a Scene titles
ship:

```sh
PDK_ALLOW_RESIZE=1
```

Getting this wrong costs three titles either way, which is why it is per-app and
not a global switch. Flipping the default globally once fixed Make a Scene and
silently broke Monopoly, Tiger Woods and Bubble Bash — **re-run the whole corpus
after changing any default.**

**Screen size.** Also per-title, with no single right answer. The whole corpus at
1024×768 scores 79 %; at 320×480 a *different* set passes. HD titles pick their
asset directory by resolution — Angry Birds HD asks for 864×480 and only ships
`1024x768_palmhd` — while Pre-era titles fail outright at TouchPad size; fourteen
`com.skaljac.*` games run at 320×480 and fail at 1024×768. webOS itself ran
Pre-resolution apps in a scaled compatibility card. The equivalent here is:

```sh
PDK_SCREEN_WIDTH=320
PDK_SCREEN_HEIGHT=480
```

The headline 81 % is best-of-both, which is what per-app overrides achieve.

## Environment variable reference

### Screen and input

| variable | default | effect |
|---|---|---|
| `PDK_SCREEN_WIDTH` | panel, else 1024 | reported and requested display width; `pdk-run` reads the connected DRM panel's mode |
| `PDK_SCREEN_HEIGHT` | panel, else 768 | reported and requested display height |
| `PDK_SCREEN_DPI` | 132 | value returned by `PDL_GetScreenMetrics` |
| `PDK_NO_CLAMP` | unset | do not clamp oversized `SetVideoMode` requests |
| `PDK_ALLOW_RESIZE` | unset | deliver `SDL_VIDEORESIZE` instead of dropping it |
| `PDK_MODE_CACHE` | unset | reuse the surface when a mode-set is identical |
| `PDK_NO_VJOY` | unset | disable the virtual accelerometer joystick |
| `PDK_ACCEL` | on | `0`: joystick 0 reads level instead of the device's accelerometer |
| `PDK_ACCEL_FLIP` | unset | negate these joystick 0 axes: any of the letters `x`, `y`, `z` |
| `PDK_ACCEL_NO_TURN` | unset | leave joystick 0's axes as the device reads them when the GL frame is turned on the card (see [graphics.md](graphics.md#turned-frames-and-full-screen-cards)) |
| `PDK_NO_FULLSCREEN` | unset | anything but `0`: keep the status bar and gesture area over the title's card instead of asking for full screen |
| `PDK_SW_NO_FRAME` | unset | leave a landscape software surface upright to sdl12-compat instead of turning it in a frame |
| `PDK_RELATIVE_MOUSE` | unset | pass a title's `SDL_ShowCursor(0)` on to sdl12-compat, which then puts a fullscreen title in relative mouse mode (taps all land at 0,0 on a touchscreen) |

### Graphics

| variable | default | effect |
|---|---|---|
| `PDK_GLES_VERSION` | auto | force ES `1` or `2` instead of probing for `glOrthof` |
| `PDK_NO_GLES` | unset | do not request an ES profile — leaves desktop GL |
| `PDK_GL_NO_ROTATE` | unset | never turn a GL title's frame on the card, whatever the shapes and its `PDL_SetOrientation` |
| `LP_NUM_THREADS` | 4 | llvmpipe rasteriser threads. **Always pin this** under emulation |
| `PDK_SOFTWARE_GL` | unset | `1`: ignore Mesa 26 and the GPU, render with llvmpipe |
| `LIBGL_ALWAYS_SOFTWARE` | by `pdk-run` | `0` when Mesa 26 or a render node with a usable sysroot driver is there, else `1` |
| `EGL_PLATFORM` | unset | `surfaceless` skips Mesa's DRI2/X11 probing |

### Audio

| variable | default | effect |
|---|---|---|
| `PDK_ALSA_DEVICE` | — | override the ALSA device name |
| `SDL_AUDIODRIVER` | pulse | **never set this to `dummy`** — see below |

### Identity

| variable | default | effect |
|---|---|---|
| `PDL_HARDWARE` | auto | override the reported device name |
| `PDL_HARDWARE_ID` | auto | override the reported hardware ID |

### Hybrid apps and System V memory

| variable | default | effect |
|---|---|---|
| `PDL_HYBRID_FD` | unset | set by `pdk-hybridd`: the plugin's socket to its page. With it, `pdk-run` takes no launch JSON and defaults `SDL_VIDEODRIVER` to `dummy`. See [hybrid.md](hybrid.md) |
| `PDK_SYSV_SHM` | unset | emulate `shmget`/`shmat`/`shmdt`/`shmctl` in `/dev/shm` when the kernel has no SysV IPC. `pdk-run` sets it for Advanced Chess. See [hybrid.md](hybrid.md) |

### Execution

| variable | default | effect |
|---|---|---|
| `PDK_QEMU` | unset | run under `qemu-arm` even where native execution is possible; per app in `pdk.env` for titles that fail natively |
| `PDK_VFPVEC` | on | `0`: do not preload `libvfpvec.so` when running natively |
| `PDK_SELFEXE` | on | `0`: do not preload `libselfexe.so` when starting through the loader |

### Debugging

| variable | effect |
|---|---|
| `PDK_DEBUG` | `pdk-run` shorthand: turns on all four traces below |
| `PDL_DEBUG` | trace every `PDL_*` call |
| `PDK_SHIM_DEBUG` | trace the SDL shim — mode-sets, joystick, hooks |
| `PDK_GLES_DEBUG` | log each OES entry point as it resolves |
| `PDK_CINEMA_DEBUG` | trace the video stub |
| `PDK_PRELOAD` | `LD_PRELOAD` for the guest, e.g. `/usr/lib/crashcatch.so` |
| `CRASHCATCH_QUIET` | suppress crashcatch's banner |

## Never use `SDL_AUDIODRIVER=dummy`

It was the single largest cause of "crashes" in this project, and it was
self-inflicted — I set it to keep test output quiet.

With the dummy driver `Mix_OpenAudio` fails, the engine stores a NULL where it
expects a sound object, and dereferences it later somewhere unrelated. The
faulting instruction in Make a Scene decoded to

```
ldr r2, [r1]          ; fetch a global pointer -> NULL
ldr r3, [r2, #0x18]   ; fault
```

which is the shape of an uninitialised singleton, not an ABI mismatch.

Give the apps a real audio driver. FIFA goes from `SIGFPE` to running, and Make a
Scene turns a hard crash into a clean reported error.

## Debugging a crash

The qemu gdbstub is unusably slow for titles that need a minute of emulated
startup. `build/crashcatch.so` is an `LD_PRELOAD` fault reporter instead — it
catches SIGSEGV/SIGFPE/SIGBUS/SIGILL/SIGABRT in-process at full speed and prints
the registers plus a `dladdr`-resolved backtrace:

```sh
PDK_PRELOAD=/usr/lib/crashcatch.so pdk-run /path/to/app thegame
```

**Caveat:** unwinding *through* the ARM signal frame is unreliable. Frame 0 lands
in glibc's signal machinery, so trust the register dump and the deeper frames, not
the top of the stack. Several hours went into a fault "inside glibc with `r0=0`"
that was only the signal-delivery path.

## Two harness traps

Both of these produced fake failures during corpus testing:

* **Long paths.** Several engines have fixed-size path buffers and report
  `Path name buffer overflow`. A ~110-character scratchpad path broke 27 titles,
  all the Angry Birds among them. Copy each app to something short — `/tmp/g/<id>`.
* **Core dumps.** qemu writes a **~1 GB core dump per crash** into the app
  directory. Testing 583 titles filled a 63 GB tmpfs. Set `ulimit -c 0`.

And when scoring results automatically: **`rc=137` means the process ignored
SIGTERM and was SIGKILLed** — that is a *success*, the app was still running.
Counting it as a failure undercounts badly.
