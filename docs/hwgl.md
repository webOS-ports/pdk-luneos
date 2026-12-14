# hwgl: a title's GL on a halium device's GPU

On a halium phone the GPU driver is Android's, reached through libhybris, and
exists only for the device's own architecture (aarch64 on the BraX3). A PDK
title is a soft-float armel process, so it cannot load that driver and gets
llvmpipe. hwgl closes the gap by forwarding the title's EGL and GL calls to a
helper process of the device's architecture, which makes them on the GPU.

It is experimental and off unless asked for: `PDK_HWGL=1`.

## Measured

BraX3 (Mali-G57 MC2, libhybris), Quake HD `timedemo` (969 frames, 720x1612):

| path | fps |
|---|---|
| llvmpipe (no hwgl) | 21.6 |
| hwgl, frames read back into `wl_shm` (`PDK_HWGL_SHM=1`) | 21.1 |
| hwgl, frames in gralloc buffers (the default) | 103.4 |
| the same, `PDK_HWGL_SWAP_INTERVAL=1` | 60.1 |

GLES 2 titles that reach their title screen or play under hwgl, compared
with llvmpipe: Fish, N.O.V.A. 2, Asphalt 6, Atlantis Sky Patrol HD, Azada,
Action Racing 3D, Orcrest and ThermalPad.

Q25 (Mali-G57 MC2, libhybris), the same timedemo at 720x720:

| path | fps |
|---|---|
| llvmpipe (no hwgl) | 31.4 |
| hwgl, gralloc frames | 124.4 |
| the same, `PDK_HWGL_SWAP_INTERVAL=1` | 71.0 |

Later runs that day gave 102 to 107 fps with hwgl, the previous build as
much as the current one: the device was slower, not hwgl.

On the Q25 these reach their title screen or play under hwgl: Fish,
N.O.V.A. 2, Atlantis Sky Patrol HD, Chained, Grave Defense HD, Supersonic HD
and Cut the Rope (apkenv, about 380 fps).

Temple Run 2 (Unity, through apkenv) first crashed in apkenv's ES2 present.
Three things of ours: a debugging check in `glGetVertexAttribiv` wrote four
values into the title's one `GLint`; the frame shims bind their texture as
0xfffffffe, after which Mali's `glGen*` hand out 0xffffffff, which apkenv
takes for none (the shims now take that name from Mali themselves, so a
title's names start over from 1); and apkenv found GL by `dlsym` on hwgl's
`libGLESv2.so` rather than the frame's (`pdk-run` puts `glfwd` in front of
hwgl's libraries). It now reaches its title screen at about 60 fps.

Not tried: any armhf device, and the TouchPad.

## How it works

```
title (armel)                                   pdk-hwgl (device arch)
  libEGL.so.1, libGLESv2.so.2, ...  (stand-ins)
  -> libhwgl.so: every call encoded  ==socket==> decoded, made through the
                                                 system libEGL/libGLES (libhybris)
  window surface = wl_surface        <==fds===== gralloc buffers, made once
  eglSwapBuffers: commit a buffer               swap: blit the pbuffer into one
```

- **libhwgl.so** (`src/hwgl/guest.c`, `gen/hwgl_gen_guest.c`) defines every
  EGL entry point and every GLES 1.0 and 2.0 function, plus the extension
  functions the installed titles import (`tools/hwgl-extra.txt`). Calls that
  return nothing are batched; a call that returns something waits for its
  answer. `usr/lib/hwgl` holds stand-ins named `libEGL.so.1`,
  `libGLESv1_CM.so.1` and `libGLESv2.so.2` (with unversioned links) that need
  libhwgl, so titles that open those names by path get it too.
- **Client-side arrays** cannot be sent when they are set, only when a draw
  says which vertices it reads. The guest keeps the array state of each
  context and sends the range each draw needs. For `glDrawElements` from an
  index buffer with client arrays it keeps a copy of what was uploaded to
  `GL_ELEMENT_ARRAY_BUFFER`, to find that range.
- **pdk-hwgl** (`src/hwgl/host.c`, `gen/hwgl_gen_host.c`) is started by
  libhwgl with its end of a socketpair as fd 3 and only a few variables of the
  title's environment (the title's `LD_LIBRARY_PATH` names soft-float
  libraries). libhybris cannot be `dlopen`ed (static TLS), so the helper is
  linked against libEGL and libGLES and takes every function by name, from
  the library of the context's GLES version. Through libhybris a GLES 2
  function called under a GLES 1 context jumps to an empty slot, so such a
  call is ignored and logged once, as Mesa ignores it. `glGetString` is
  answered per context version (a GLES 1 context after a GLES 2 one got the
  GLES 3.2 strings before).
- **Handles**: contexts, surfaces and images are numbered round 1 to 255
  rather than taking the lowest free number, so a title that kept a handle
  it destroyed does not reach the next context made (PCSX ReARMed's GLES 1
  context was found by the frame shims as the GLES 2 one before it).
- **Clip planes**: GLES 1 drivers have at least one user clip plane; Mali
  has one, Mesa six. A plane past the driver's is reported off,
  and calls on it do nothing and raise nothing: Monopoly asked about six,
  the error stood until its own `glGetError` after a texture upload, and it
  took its font for failed.
- **Windows** are pbuffers in the helper. At the first swap the helper makes
  four gralloc buffers (`eglHybrisCreateNativeBuffer`), sends their handles
  and fds, and the title wraps each in a `wl_buffer` through the compositor's
  `android_wlegl`. Each swap blits the pbuffer into a free one, on the GPU,
  behind a fence, and the title commits the one the previous swap finished:
  frames are one swap late. A title that stops swapping (a menu drawn once,
  a loading screen) would keep its last frame unshown, so a thread of
  libhwgl's presents a frame still pending 0.1 s after its swap
  (`HWGL_OP_E_PRESENT_PENDING`: the helper waits for its fence). A swap
  that then has no frame ready still commits the surface, since titles whose
  SDL waits for a frame callback after each swap would otherwise wait for the
  flush every frame (8.5 fps in place of 21). When the
  window changes size the pending frame is presented first, and buffers the
  compositor still holds are kept until it releases them, so the surface is
  never left without one. Where `android_wlegl` is missing, frames are read
  back into shared memory for `wl_shm` instead, at llvmpipe's speed.
- **Threads**: EGL's current context is per thread, and titles that load
  textures on a thread of their own (apkenv's Android games) or render on one
  have several. The guest keeps each thread's binding; before a GL call from
  a thread whose context is not the helper's current one, it sends a switch,
  and the helper makes that thread's context current. Thread-local variables
  cost a call on each read in a shared library, so they are read only once a
  second thread has made a context current while another thread had one; a
  context handed from one thread to another is not that. A context destroyed
  while current lives until it is released, as EGL has it.
- **Buffer objects** are mirrored in the guest (array and index buffers, per
  share group). `glMapBufferOES` hands out the mirror, `glUnmapBufferOES`
  uploads it whole with `glBufferSubData`.
- **EGLImages** of GL textures and renderbuffers are made by the helper, and
  `glEGLImageTargetTexture2DOES` and `glEGLImageTargetRenderbufferStorageOES`
  use them there; `eglBindTexImage` binds a pbuffer as a texture.
- The encoders and decoder are generated from the Khronos registry:
  `make hwgl-regen REGISTRY=<gl.xml>` rewrites `src/hwgl/gen` (kept in the
  tree so a build needs no registry).

## Building and running

```
make                       # libhwgl and the stand-ins, with the other shims
make pdk-hwgl HWGL_CC="<the device's compiler> --sysroot=<its sysroot>"
make test-hwgl             # both ends on the build host's EGL (see below)
```

`make install` and `make dist` carry `usr/lib/hwgl`. The helper is not in the
armel download: LuneOS's `pdk-installer` recipe builds it for the device and
installs it as `/usr/libexec/pdk/pdk-hwgl`, outside `/opt/pdk`, which the
installer replaces whole. By hand, copy `build/pdk-hwgl` to `/opt/pdk/pdk-hwgl`;
`pdk-run` takes that one first. Then:

```
PDK_HWGL=1 /opt/pdk/pdk-run <app dir> <binary>
```

or `PDK_HWGL=1` in the app's `pdk.env`. `pdk-run` puts `usr/lib/hwgl` first
in the library path. With `PDK_HWGL_PRELOAD=1` (set for KOReader) it also
preloads libhwgl and the stand-ins, for titles started by a launcher of
their own that sets its own path (KOReader's `webos-launcher` gives luajit
only its `libs` folder, and luajit took Mesa's EGL from the loader's default
path). Not for others: a preload comes before the GL shims, which find GL
with `dlsym(RTLD_NEXT)` and then miss libhwgl. For apkenv titles `usr/lib/glfwd` comes
in front of hwgl's libraries.

`make test-hwgl` runs `tests/test_hwgl.c` (a GL program linked against a
host build of libhwgl, drawing through the helper on the host's Mesa with no
display, and reading the pixels back) and `tests/test_hwgl_wire.c` (messages
libhwgl would never send, each of which must stop the helper rather than
crash it). Distribution Mesa builds lack GLES 1, so that part runs only with
`YOCTO_X86=<tmp>/sysroots-components/corei7-64`, whose Mesa has it.

What the host tests cannot reach is the window path (a compositor and
`android_wlegl`): the flush of a pending frame and buffers kept across a
resize were checked on the BraX3 with Blades of Fury, NDrive, Snes9x and
ScummVM.

`tests/test_hwgl.c` also runs on a device, against its own GPU: build it for
armel against `$(OUT)/hwgl/libhwgl.so` and start it with the sysroot's
`ld-linux.so.3 --library-path <sysroot>/usr/lib/hwgl:...` and
`PDK_HWGL_HELPER=<pdk-hwgl>`. It passes on the Q25 and the BraX3.

## Variables

| variable | effect |
|---|---|
| `PDK_HWGL=1` | use hwgl (pdk-run) |
| `PDK_HWGL_HELPER` | the helper's path (pdk-run sets `/opt/pdk/pdk-hwgl`, else `/usr/libexec/pdk/pdk-hwgl`, whichever is there) |
| `PDK_LIBEXEC` | where pdk-run looks for the image's helper (default `/usr/libexec/pdk`) |
| `PDK_HWGL_SWAP_INTERVAL=n` | in place of the title's own `eglSwapInterval`: above 0, each swap waits for the compositor's frame callback (the display's rate); 0 does not wait |
| `PDK_HWGL_SHM=1` | frames through `wl_shm`, not gralloc |
| `PDK_HWGL_EGL_PLATFORM` | `EGL_PLATFORM` for the helper (default `null`; `surfaceless` for Mesa) |
| `PDK_HWGL_DEBUG=1` | log contexts, surfaces, frame timing; name the library and offset of a crash (for `SIGSEGV`, `SIGBUS` and `SIGILL` only where nothing handles them yet: libvfpvec's `SIGILL` emulation must keep its own) |
| `PDK_HWGL_CHECK=1` | the helper calls `glGetError` after every call and logs shader and link failures |
| `PDK_HWGL_TRACE=n`, `PDK_HWGL_TRACE_FROM=m` | log n calls from call m, with their first words |
| `PDK_HWGL_PRELOAD=1` | preload libhwgl and the stand-ins too (pdk-run; set for KOReader) |
| `PDK_HWGL_CLIP_PLANES=n` | take the driver to have n GLES 1 clip planes (the tests make Mesa's six Mali's one) |

## Limits

- `GL_OES_mapbuffer` maps for writing only (the extension offers no more), and
  unmapping uploads the whole buffer, however little was written.
- EGLImages of native buffers cannot be made (a title has none the helper
  could reach), and there are no native pixmaps (webOS had none either).
- Threads that draw in turn into contexts of their own pay a switch each time
  the helper changes between them.
- The helper trusts the title it serves (the same user, over a socketpair
  only they share): it keeps its reads within each message but leaves sizes
  the GL implies, such as a texture's bytes, to libhwgl, which computes them
  with the same rules.
