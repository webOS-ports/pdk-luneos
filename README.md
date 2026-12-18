# pdk-luneos

Run legacy webOS **PDK/SDL** applications on **LuneOS**: the native games and
apps of 2010–2012, and the hybrid web apps that carry a PDK plugin.

Legacy PDK apps are ARMv7 **soft-float (softfp)** binaries linked against about
twenty Palm libraries. They render straight to `/dev/fb0` through a proprietary
Qualcomm GL stack. LuneOS is hard-float or 64-bit, gives an app no framebuffer,
and none of those Palm libraries exist any more. This project replaces the Palm
side of that contract with clean-room reimplementations on modern components
(Mesa, SDL2 with sdl12-compat, glibc), so the original retail binaries load and
run unmodified.

Nothing here patches a game's files. Where a single title's own code fails on
any device, `libtitlefix.so` fixes it at run time; the shipped binary is never
changed.

## Status

| Where | Result |
|---|---|
| BraX3 phone, 6 Dec 2026 | Museum list (Curator's Choice and Revisionist History), 148 apps: **136 reach a usable screen**, 6 more with a visible problem, 4 broken, 2 not installable. **55 of its 57 native PDK titles work.** The other two are VLC (its binary names an interpreter that is missing) and a Basilisk II copy installed before `appinstalld` set executable bits. |
| Q25, 11 Dec 2026 | Legacy-compat suite: **135 of 139** titles start. |
| PineTab2 (RK3566, Mali-G52) | Runs titles natively, with hardware GL through Panfrost (Mesa 26.2 from `tools/mk-mesa26.sh`). |
| x86-64 headless under `qemu-arm`, Aug 2026 | Whole native catalogue: 478 of 583 start and stay running (81 %). |

"Works" means the title reaches a usable screen, such as a menu, a level or its
main view. It is not a play-through: expect rough edges further in.

A static audit of every title's undefined SDL, PDL and GL symbols found all of
them provided (560 of 560 apps). No title fails for a missing symbol.

![Quake HD running on LuneOS](quake-on-luneos.png)

## How it works

Debian's **armel** port uses exactly the PDK's ABI, the same EABI5 soft-float
calling convention. So a complete modern userland drops in with nothing to
recompile. The whole app process is softfp: game, SDL, Mesa and glibc. The
boundary with the hard-float host is the **Wayland socket**, not any function
call.

On ARMv7 devices, and on arm64 kernels that can run 32-bit code, the CPU runs
the titles natively. Elsewhere, for example on the x86-64 emulator, they run
under `qemu-arm`. `tools/pdk-run` decides which. It also sets up the Wayland,
PulseAudio and GL environment and reads the app's `pdk.env` overrides. It is
the one launcher for every title.

On top of the armel base sit the shims that supply what only Palm ever shipped:

- `libpdl.so` is the PDK's own API, rewritten against LuneOS services. It also
  carries the JavaScript bridge for hybrid apps, System V shared memory, and
  `/proc/meminfo` as a webOS device showed it.
- `libSDL-1.2.so.0` carries webOS's SDL extensions over sdl12-compat: Palm's
  GL attribute numbers, the accelerometer as joystick 0, multi-touch, and
  software surfaces drawn through GL.
- `libGLES_CM.so` provides the GLES1 entry points Mesa hides, and decodes ATC
  and PVRTC textures. `libgles2frame.so` presents GLES 2 titles.
- `libSDL_cinema.so` stands in for Palm's video library.
- Smaller preloads cover what some titles need:
  - `libvfpvec.so` runs VFP short-vector code that ARMv8 CPUs no longer
    execute;
  - `libcxxarmel.so` fills libstdc++ symbol versions;
  - `glfwd/` holds the GL forwarders for apkenv titles;
  - `libselfexe.so` makes `/proc/self/exe` name the title when it starts
    through the loader;
  - `libtitlefix.so` applies per-title fixes.

Full detail: **[docs/architecture.md](docs/architecture.md)**.

## On a LuneOS device

A LuneOS image does not carry the runtime. Palm's libraries and fonts may not be
redistributed, and the rest is about 500 MB that most owners never use. Instead,
First Use offers **"Legacy webOS games"** under *Proprietary*. If the owner
accepts, `pdk-install` downloads three parts, checks each against a pinned
checksum, and assembles them under `/var/lib/pdk` (`/opt/pdk` points there):

- the Debian armel libraries;
- the Palm overlay;
- this project's `make dist` tarball.

See [docs/installer.md](docs/installer.md).

Apps install as usual through `appinstalld`. SAM starts `"pdk"` and `"game"`
apps through `/opt/pdk/pdk-run`. `pdk-hybridd` runs the plugins of hybrid web
apps for their pages ([docs/hybrid.md](docs/hybrid.md)).

The image side is the `pdk-installer` and `pdk-tools` recipes in meta-luneos
(`recipes-pdk/`). This repository's own `yocto/` layer can build the sysroot
from source instead ([docs/yocto.md](docs/yocto.md)).

## Building and testing

```sh
make sysroot   # one-time: the armel sysroot from Debian packages (~500 MB)
make           # the shims, built with clang for armv7 softfp
make test      # host unit tests; need no device and no network
make dist      # build/pdk-luneos-armel-<version>.tar.xz and .sha256, reproducible
```

To run a game on an x86 workstation against your own Wayland compositor:

```sh
tools/pdk-run /path/to/app theGameBinary
```

See [docs/building.md](docs/building.md) and [docs/running.md](docs/running.md).

## Documentation

| | |
|---|---|
| [architecture.md](docs/architecture.md) | The ABI insight, the sysroot model, what each shim does and why |
| [building.md](docs/building.md) | Building the shims and the sysroot from source |
| [running.md](docs/running.md) | Launching, the environment-variable reference, per-app `pdk.env` |
| [installer.md](docs/installer.md) | The on-device installer, what it downloads and how the downloads are made |
| [hybrid.md](docs/hybrid.md) | PDK plugins inside Mojo and Enyo web apps |
| [compatibility.md](docs/compatibility.md) | The catalogue, test methodology, fixes ranked by titles recovered |
| [graphics.md](docs/graphics.md) | EGL/Mesa, the GLES-profile problem, performance |
| [hwgl.md](docs/hwgl.md) | Hardware GL on halium devices through a forwarding helper (experimental) |
| [classic.md](docs/classic.md) | Palm OS applications: a card for MotionApps' Classic engine |
| [pipc.md](docs/pipc.md) | The luna-sysmgr PIpc wire protocol and the recovered 3.0.5 message IDs |
| [reverse-engineering.md](docs/reverse-engineering.md) | How the Palm binaries were analysed, and what may not be redistributed |
| [yocto.md](docs/yocto.md) | The `yocto/` layer: building the sysroot inside a LuneOS build |
| [troubleshooting.md](docs/troubleshooting.md) | Symptom → cause, including the mistakes that cost the most time |

## Repository layout

```
src/libpdl.c              libpdl.so: the PDK API on LuneOS; linked with pdl_js.c,
                          hybrid_wire.c, sysv_shm.c, meminfo.c, pmlog_lock.c
src/sdl_webos_shim.c      libSDL-1.2.so.0: webOS's SDL extensions over sdl12-compat;
                          linked with accel.c, palm_glattr.c, swframe.c, sdl_rwops.c,
                          deadhosts.c, hugepages.c
src/gles_oes_shim.c       libGLES_CM.so: GLES1 OES entry points; texdecode.c (ATC, PVRTC)
src/gles2_frame.c         libgles2frame.so: the frame of GLES 2 titles; glsl_fixup.c
src/sdl_cinema_stub.c     libSDL_cinema.so stub (CIN_Init returns non-zero for success)
src/vfpvec*.c             libvfpvec.so: VFP short-vector emulation
src/gl_forward.c          glfwd/libGLESv2.so, libGLESv1_CM.so: GL for apkenv titles
src/egl_forward.c         glfwd/libEGL_title.so: EGL for titles that wrap EGL themselves
src/cxxarmel.c            libcxxarmel.so: libstdc++ symbol versions Debian armel asks for
src/selfexe.c             libselfexe.so: /proc/self/exe as the title under the loader
src/hwgl/                 hwgl/libhwgl.so and pdk-hwgl: GL on a halium device's GPU
                          through a helper of the device's architecture (PDK_HWGL=1)
src/classic/              classic: the card MotionApps' Classic (Palm OS 5) engine runs in;
                          apps/classic is its package, without the engine
src/titlefix.c            libtitlefix.so: run-time fixes for single titles
src/present_geom.c        shared: placing a title's frame on the card
src/hybridd.c             pdk-hybridd: runs hybrid apps' PDK plugins for their pages
src/pdkhost.c             standalone PIpc host, for apps still on Palm's libnapp
src/crashcatch.c          LD_PRELOAD fault reporter (registers + resolved backtrace)
src/egltest.c             minimal EGL/GLES2 probe with no SDL in the way

tools/pdk-run             the launcher, /opt/pdk/pdk-run on the device
tools/installer/          pdk-install and its systemd units (First Use opt-in);
                          classic-install, the same for Classic
tools/pdk-sysroot-assemble  builds the sysroot from pinned downloads, on device or host
tools/debian-armel.*      the Debian package list and its lock file
tools/mk-palm-overlay     the Palm overlay tarball, from webOS images you own
tools/mk-sysroot.sh       builds the sysroot on a development host, unprivileged
tools/mk-mesa26.sh        cross-builds Mesa 26 with Panfrost for the armel sysroot
tools/install-games.sh    development helper: unpack IPKs onto a target over ssh
tools/resolve-deps.py     resolve missing armel sonames against Debian Contents
tools/DecompileAll.java   Ghidra headless script: decompile + call/string map
tools/systemd/            pdk-hybridd socket and service
web/hybrid.js             the page side of hybrid apps

tests/                    host unit tests (make test)
yocto/                    BitBake layer that builds the sysroot from source
docs/                     see the table above
```

Not in git, by design: `sysroot/`, `reference/`, `testapp/` and `pkgcache/`.
They hold either half a gigabyte of downloads that can be regenerated or
material extracted from proprietary webOS images. See
[reverse-engineering.md](docs/reverse-engineering.md).

## Licence

Apache-2.0, see [LICENSE](LICENSE). This covers the code in this repository
only. It does not cover the Palm/HP libraries, fonts or application packages it
interoperates with, none of which are redistributed here.
