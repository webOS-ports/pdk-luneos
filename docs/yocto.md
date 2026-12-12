# Building into a LuneOS image

The `yocto/` directory in this repository is a complete BitBake layer
(`meta-pdk`). Adding it to a LuneOS build produces `/opt/pdk` in the image —
sysroot, shims and launcher — instead of hand-copying files to a device.

> **Status.** LuneOS images do not use this layer's sysroot today. They ship
> `pdk-installer` (in `packagegroup-luneos-extended`), which downloads the
> Debian armel packages, the Palm overlay and this project's `make dist` tarball
> on the device when its owner opts in; see [installer.md](installer.md).
> `pdk-tools` (the launcher and the `/lib/ld-linux.so.3` link) is built either way.
>
> This layer, built through the `pdk-armel` multiconfig, makes the same
> sysroot from source instead. It was verified to build on scarthgap
> (`MACHINE=tissot-halium`):
>
> * `bitbake mc:pdk-armel:pdk-sysroot-image` builds a 42 MB `tar.xz`
> * `bitbake packagegroup-luneos-pdk` builds; `/opt/pdk/sysroot` is 141 MB
>   unpacked, a 58 MB ipk, plus `/opt/pdk/pdk-run`
> * every shim in the image reports `0x5000200, Version5 EABI, soft-float ABI`
> * `libSDL-1.2.so.0` carries `SONAME libSDL-1.2.so.0` and
>   `NEEDED libSDL12compat.so.0`, so the soname swap works as designed
> * `swrast_dri.so` (llvmpipe), `msm_dri.so` and `kgsl_dri.so` (freedreno) are
>   all present
>
> LuneOS has since moved to **wrynose**; figures above are from scarthgap.
> Titles have run on a Yocto-built sysroot on sargo (Pixel 3a, Adreno 615),
> natively and with freedreno: Pool 3D, Aftermath XHD and Asphalt 5
> (pdk-luneos `02436a7`). The device results in the README were measured on
> installer-assembled sysroots.

## The problem this has to solve

A PDK application and everything it loads must be **ARM soft-float**. LuneOS is
hard-float. So the build has to produce two userlands with incompatible ABIs and
put one inside the other.

BitBake has exactly the right mechanism for this: **multiconfig**. A second
configuration, with its own `TMPDIR` and its own tune, builds the soft-float tree
from the same recipes; the main build consumes the result through `mcdepends`.

```
mc:pdk-armel   ──build──▶  pdk-sysroot-image (tar.xz, ARM softfp)
                                   │
                                   │ mcdepends
                                   ▼
main build     ──────────▶  pdk-sysroot ──▶ /opt/pdk/sysroot in the image
                            pdk-tools   ──▶ /opt/pdk/pdk-run
                            qemu-user-arm  (x86 / arm64 targets only)
```

The tune is the whole trick:

| tune | `TUNE_FEATURES` | ELF flags | |
|---|---|---|---|
| `armv7athf-neon` | includes `callconvention-hard` | `0x5000400` | LuneOS |
| `armv7at-neon` | no `callconvention-hard` | `0x5000200` | this multiconfig, Debian armel |

`armv7at-neon` is EABI5 with the soft-float *calling convention* over a real
VFP/NEON unit — byte-for-byte the ABI Palm's 2010 toolchain emitted. That is what
`conf/machine/pdk-armel.conf` selects.

## Enabling it

**In a LuneOS checkout**, the recipes are already in `meta-luneos` (see
[Where the recipes live](#where-the-recipes-live)), so there is no
`bblayers.conf` change to make. Anywhere else, add the standalone layer:

```
BBLAYERS += "/path/to/pdk-luneos/yocto"
```

Either way, in `conf/local.conf`:

```
BBMULTICONFIG = "pdk-armel"
PDK_QEMU_USERMODE_ONLY = "1"

# Masking the webOS and BSP layers in the multiconfig makes bitbake warn once per
# empty layer on every parse. These must live here, not in the multiconfig:
# cooker.py reads them from the base datastore, via
# collection_priorities(..., self.data), even though the warning is per-mc.
BBFILE_PATTERN_IGNORE_EMPTY_meta-luneui = "1"
BBFILE_PATTERN_IGNORE_EMPTY_pine64-luneos-layer = "1"
# ... one per masked layer; see conf/local.conf in the LuneOS tree
IMAGE_INSTALL:append:pn-luneos-image = " packagegroup-luneos-pdk"
IMAGE_INSTALL:append:pn-luneos-dev-image = " packagegroup-luneos-pdk"
```

**Scope that append with `:pn-`.** A bare `IMAGE_INSTALL:append` is global: it
lands on *every* image in the build, including the initramfs, which is how
141 MB of `/opt/pdk` ends up somewhere it very much should not be —

```
The initramfs size 652101(K) exceeds INITRAMFS_MAXSIZE: 131072(K)
```

— and on `pdk-sysroot-image` itself, which would then try to install the
LuneOS-side packagegroup into the soft-float guest tree. The multiconfig
defends against the second case with `IMAGE_INSTALL:remove`; nothing defends
against the first but naming the images you mean.

Then build normally:

```sh
bitbake luneos-image
```

The multiconfig dependency pulls the soft-float userland in automatically. To
build just that part:

```sh
bitbake mc:pdk-armel:pdk-sysroot-image
```

`PDK_QEMU_USERMODE_ONLY` is read only by `qemu_%.bbappend`, which narrows target
qemu to `arm-linux-user` and drops SDL, KVM, Xen and virgl. Left unset, the layer
changes nothing about anyone else's qemu.

It is a private variable rather than a `DISTRO_FEATURE` on purpose.
`DISTRO_FEATURES` is part of the task signature of a large share of recipes, so
adding one to an existing build invalidates sstate broadly and triggers a big
rebuild — a steep price for configuring a single recipe.

## What each recipe does

| recipe | |
|---|---|
| `conf/machine/pdk-armel.conf` | the soft-float pseudo-machine |
| `conf/multiconfig/pdk-armel.conf` | separate `TMPDIR`, minimal distro features, Mesa cut down to swrast + freedreno |
| `pdk-sysroot-image` | the soft-float rootfs: glibc, Mesa, SDL2 + sdl12-compat, SDL helpers, codecs, and the shims |
| `sdl12-compat` | stock upstream, with its soname renamed to `libSDL12compat.so.0` on `pdk-armel` so the webOS shim can own `libSDL-1.2.so.0` |
| `pdk-luneos` | the four shims. `COMPATIBLE_MACHINE = "pdk-armel"` — building them hard-float would corrupt every float crossing into them |
| `pdk-sysroot` | unpacks the result into `/opt/pdk/sysroot` in the main image |
| `pdk-sysroot-fonts` | the font filenames twelve titles open by absolute path |
| `pdk-tools` | `pdk-run` and `install-games.sh` |
| `packagegroup-luneos-pdk` | the lot, plus `luna-send` and a PulseAudio server |
| `qemu_%.bbappend` | trims target qemu, only when `PDK_QEMU_USERMODE_ONLY = "1"` |

## Two modes for the sysroot

### Mode 1 — built from source (default)

Everything comes out of OpenEmbedded recipes at the soft-float tune. Clean,
reproducible, no Debian involved, and the correct long-term answer.

Costs: it builds glibc, LLVM and Mesa a second time, which is not cheap. And it
cannot supply the Palm libraries some titles need — those are not
redistributable and are not built from source by anyone.

### Mode 2 — a tarball from `tools/mk-sysroot.sh`

```
PDK_SYSROOT_TARBALL = "file:///srv/pdk/pdk-sysroot.tar.xz"
PDK_SYSROOT_TARBALL_SHA256 = "..."
```

Skips the multiconfig entirely and installs a tree assembled outside BitBake from
Debian armel packages plus the optional proprietary overlay. This is what the
measured compatibility numbers refer to, and it is the only route that gets the
legacy ffmpeg 0.6 libraries, `libpalmvibe.so` and Palm's `libSDL_mixer` that some
titles need.

Use mode 2 to reproduce known-good behaviour; use mode 1 for something shippable.

## Known gaps

**1. The compositor must offer `xdg_wm_base`.** oe-core's SDL2 (2.30 and
newer) has no `wl_shell` backend. webOS-ports' luna-surfacemanager offers
`xdg_wm_base` (`23c5af8` and later), so LuneOS is fine. An older or upstream
webOS OSE compositor offers only `wl_shell` and `wl_webos_shell`; a game then
builds and runs but never gets a window. See
[architecture.md](architecture.md#the-wayland-shell-was-a-pin-now-fixed).

**2. Fonts — mostly a non-issue.** LuneOS already ships the complete Prelude
family through `luna-init-fonts`, all 34 faces the legacy image had, so
`pdk-sysroot-fonts` simply depends on it. What LuneOS does not carry is the
Microsoft core fonts Palm licensed (Arial, Times New Roman, Courier New, Georgia,
Verdana, Lucida Console) plus four CJK faces. Liberation is metric-compatible with
the first three — same advance widths, so text laid out for Arial still fits —
and Georgia/Verdana fall back to a face that reflows. `PDK_LEGACY_FONTS` takes the
originals from a device image if you have one.

**3. LLVM needs `LLVM_HOST_TRIPLE` for cross builds.** oe-core's llvm recipe
never sets it for `class-target`, so CMake detects the build machine and emits
`LLVM_NATIVE_ARCH X86` with `LLVM_NATIVE_TARGET` undefined.
`LLVMInitializeNativeTarget()` is `#ifdef LLVM_NATIVE_TARGET … #else return 1`,
so it registers nothing and llvmpipe can never create an execution engine —
on any cross-built OE target, emulated or not.

`meta-luneos/recipes-devtools/llvm/llvm_%.bbappend` adds
`-DLLVM_HOST_TRIPLE=${TARGET_SYS}`. With it, llvmpipe works under `qemu-arm` and
is about **6x** faster than softpipe (measured: 172 vs 26 buffers, 351 vs 61
frame callbacks over 45s). Worth sending upstream.

**4. GPU drivers.** `conf/multiconfig/pdk-armel.conf` selects
`swrast,freedreno`. freedreno has run on sargo's Adreno 615 (a6xx). The
TouchPad's Adreno 220 (a2xx) has not been tried. Mali devices need Panfrost,
which this multiconfig does not build; `tools/mk-mesa26.sh` cross-builds it into
a sysroot's `usr/lib/mesa26`. On the emulator llvmpipe is used and works.

**5. `SRCREV` is pinned to a commit, not a tag.** `pdk-luneos_git.bb` and
`pdk-tools_1.0.bb` name an explicit revision, which is right, but it has to be
bumped by hand whenever the shims change. Cut a tag and pin to that once the
interface settles.

**6. Image size.** The soft-float userland is a second glibc, a second Mesa and a
second SDL2 — a few hundred megabytes. On a 4 GB device that matters. Nothing in
the layer tries to deduplicate against the host userland, and it could not: the
ABIs differ.

## Where the recipes live

> **wrynose and scarthgap have diverged.** The copy in a LuneOS wrynose tree
> carries adaptations this repository's does not — `INHERIT_DISTRO:remove =
> "create-spdx"`, a `do_install:append()` scrubbing `RECIPE_SYSROOT` out of the
> installed `.pc` files, and no `S = "${WORKDIR}/git"` because wrynose OE splits
> `UNPACKDIR` from `S` natively. This repository still carries
> `UNPACKDIR ??= "${WORKDIR}"` as a scarthgap backport, which on wrynose would
> shadow the real variable. **Do not sync the two wholesale in either direction** —
> diff and move individual changes.

Two copies, deliberately:

* **`yocto/` in this repository** is the upstream copy and a complete standalone
  layer (`meta-pdk`), so the recipes are versioned alongside the code they build
  and anyone can use them without meta-webos-ports.
* **`meta-webos-ports/meta-luneos/`** carries the deployed copy in a LuneOS
  checkout — `recipes-pdk/`, `recipes-graphics/sdl12-compat/`,
  `recipes-devtools/qemu/`, plus `conf/machine/pdk-armel.conf` and
  `conf/multiconfig/pdk-armel.conf`. `conf/layer.conf` is not copied; meta-luneos
  has its own, and its `BBFILES` glob picks `recipes-pdk` up automatically.

Only one of the two should ever be in `bblayers.conf` — having both would give
BitBake duplicate recipes. In a LuneOS checkout that is meta-luneos, and no
`bblayers.conf` change is needed at all.

When changing a recipe, change it here and copy across. Keep an eye on drift.

## Verifying a build

The check that matters, on the built image:

```sh
readelf -h /opt/pdk/sysroot/usr/lib/libpdl.so | grep Flags
# Flags: 0x5000200, Version5 EABI, soft-float ABI
```

If that says hard-float, the multiconfig tune did not take effect and nothing
involving a `float` will work correctly.

Then:

```sh
/opt/pdk/pdk-run /usr/palm/applications/com.example.game thegame
```
