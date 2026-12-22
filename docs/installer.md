# Installing on the device, at the owner's request

A LuneOS image does not carry the PDK runtime. Palm's libraries and fonts
cannot be redistributed, and the rest is some 500 MB that most owners will
never use. Instead the image carries a small free installer, and First Use
offers "Legacy webOS games" under *Proprietary*, beside Widevine. Ticking it
sets the `enableLegacyPdk` system preference. On Wi-Fi the download starts
without asking; on mobile data `extras-confirm` asks once, in a single prompt
for every proprietary extra the owner chose. Once confirmed, the installer
fetches everything, checks it and sets it up under `/var/lib/pdk`, which
`/opt/pdk` points at.

It works the way `widevine-install` does, and uses the same progress
dashboard and notifications.

## What is downloaded

| part | from | pinned by |
|---|---|---|
| Debian bookworm armel libraries (106 packages, 59 MB) | deb.debian.org, else snapshot.debian.org | `tools/debian-armel.lock`: size and SHA-256 of each `.deb` |
| Palm's libraries and fonts (25 MB) | wherever the image's builder hosts `palm-overlay.tar.xz` | its SHA-256 and size in the recipe |
| the shims and `pdk-run` | pdk-luneos's release, `make dist` | its SHA-256 and size in the recipe |

Once installed it takes about 510 MB.

`tools/pdk-sysroot-assemble` does the work, on the device and on a build host
alike: it needs only Python's standard library (no dpkg, bash or patchelf).
It downloads into a cache, refuses any file whose size or checksum differs,
unpacks the `.deb`s and tarballs so that nothing can land outside the tree,
makes the links `mk-sysroot.sh` makes, and builds the new tree beside the old
one, swapping them only when it is complete.

The installer records what it installed in `/var/lib/pdk/installed.json`.
When an image update pins other files (a new lock, overlay or shims), it
installs them at the next boot or preference change without asking again.

## The pieces

- `tools/installer/pdk-install`: waits for the shared confirmation, then runs
  the assembler, showing the progress dashboard and the toasts. The one
  download prompt is `extras-confirm`'s (the `proprietary-extras-confirm`
  package), not this installer's.
- `tools/installer/pdk-install-ifenabled`, `pdk-install.path`,
  `pdk-install.service`: run it when `enableLegacyPdk` turns on, and at each
  online boot.
- `/etc/pdk/sources.conf`, written by the recipe: where the overlay and the
  shims come from, and their checksums. A tarball cannot carry its own
  checksum, so these live in the recipe, not in this repository.

## Making the downloads

The Debian lock, after changing `tools/debian-armel.packages`:

```sh
tools/mk-debian-lock
```

The Palm overlay, from webOS images you own:

```sh
tools/mk-palm-overlay --touchpad /path/to/nova-cust-image-topaz.rootfs \
                      --veer /path/to/veer-2.1.1-rootfs --out palm-overlay.tar.xz
```

`tools/palm-overlay.list` names its 106 files and 26 links: every file in the
sysroot the catalogue was tested against that is byte-identical to one in the
TouchPad's webOS 3.0.5 or the Veer's 2.1.1. The same images give the same
tarball and SHA-256.

The shims and `pdk-run`:

```sh
make SYSROOT=... dist     # build/pdk-luneos-armel-<version>.tar.xz and .sha256
```

Entries are sorted, owned by root and dated at the commit, so a commit and a
toolchain give one checksum.

## Testing

`make test` runs `tests/test_assemble.py` and `tests/test_pdk_install.py`
with the C tests. They build small `.deb`s and tarballs as they go and
replace `luna-send` and `uname` with scripts, so they need neither a network
nor a device.

To check a real tree, assemble one on the host and compare it with a
device's:

```sh
tools/pdk-sysroot-assemble --dest ~/pdk-check --lock tools/debian-armel.lock \
    --overlay palm-overlay.tar.xz --overlay-sha256 ... \
    --shims build/pdk-luneos-armel-<version>.tar.xz --shims-sha256 ...
```
