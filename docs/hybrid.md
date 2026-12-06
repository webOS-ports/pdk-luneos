# Hybrid apps: PDK plugins in a web page

A webOS hybrid app is a Mojo or Enyo web app with a PDK executable in its
folder. The page names that executable in an element:

```html
<!-- Mojo -->
<object type="application/x-palm-remote" width="0" height="0">
  <param name="exe" value="plugin">
  <param name="Param1" value="...">
</object>
<!-- Enyo 1: enyo.Hybrid renders this with attributes instead -->
<object type="application/x-palm-remote" exe="plugin" param1="..."></object>
```

webOS's browser started the executable and gave the element one function for
each one the plugin registered. A call such as `node.decode(x)` was
synchronous: the plugin's reply was the return value, and its exception was
thrown. When the plugin called `PDL_CallJS("f", ...)`, the browser called the
element's own `f`. Enyo's `enyo.Hybrid` also listens on the element's
`__PDL_PluginStatusChange__` for `"connected"`, `"ready"` and
`"disconnected"`.

LuneOS's web runtime has no such element. Three parts take its place:

| part | where | what it does |
|---|---|---|
| `web/hybrid.js` | `/usr/palm/frameworks/pdkhybrid/hybrid.js`, loaded by mojo-compat.js and enyo.js | finds the elements, adds the functions, delivers the plugin's calls and status |
| `pdk-hybridd` (`src/hybridd.c`) | `/usr/sbin/pdk-hybridd`, socket-activated on `127.0.0.1:47391` | starts each plugin through `pdk-run` and relays calls both ways |
| the bridge in libpdl (`src/pdl_js.c`) | `libpdl.so` in the PDK sysroot | `PDL_RegisterJSHandler`, `PDL_JSRegistrationComplete`, `PDL_CallJS` and the rest, over the socket in `PDL_HYBRID_FD` |

```
page (hybrid.js) --HTTP, 127.0.0.1:47391--> pdk-hybridd --socket pair--> plugin (libpdl)
       ^-------------- event stream <-----------'
```

## The page's side

`hybrid.js` does nothing until an `application/x-palm-remote` element is in
the page. A `MutationObserver` watches for one, including elements Enyo
renders later. For each element it:

1. sends `POST /start` with the executable, its parameters and the element's
   size, and gets an id back;
2. opens `GET /events?id=...`, an event stream: status changes, `ready` with
   the names the plugin registered, and `call` for each `PDL_CallJS`;
3. on `ready`, adds one function per name to the element. Each sends a
   synchronous `POST /call` and returns the reply or throws the exception;
4. when the element leaves the page, sends `POST /stop`. An element with
   `x-palm-cache-plugin="true"` keeps its plugin.

Requests go as `text/plain`, so no CORS preflight is needed.

## pdk-hybridd

```
pdk-hybridd [--port N] [--pdk-run PATH] [--apps DIR:DIR...] [--log-dir DIR]
            [--call-timeout S] [--grace S] [--first-grace S]
```

The defaults are port 47391, `/opt/pdk/pdk-run`, and the three LuneOS app
folders (`/media/cryptofs/apps/...`, `/media/developer/apps/...`,
`/usr/palm/applications`), with logs in `/var/log`. Under systemd it takes
its listening socket from `pdk-hybridd.socket` (`tools/systemd/`).

Who may start what:

- The app is identified by the request's `Referer`, which a page cannot
  set. A web app's pages are `file://<appId>-webos/...`.
- A plugin is only started for an installed app whose `appinfo.json` has
  `"plug-ins": true`, and only from that app's own folder.
- Only the app that started a plugin can use its id.

The page keeps the event stream open while it lives. If the stream closes
and does not reopen within `--grace` seconds (5), the page is gone and the
plugin is stopped. A plugin whose page never opens the stream is stopped
after `--first-grace` seconds (30). A call with no answer within
`--call-timeout` seconds (60) gets an exception.

The plugin runs as `pdk-run <app folder> <exe> <params...>`. Its environment
adds `PDL_HYBRID_FD` (its end of a socket pair) and `PDK_HYBRID=1`, and, when
the page gave them, `PDK_HYBRID_WIDTH` and `PDK_HYBRID_HEIGHT`. With
`PDL_HYBRID_FD` set, `pdk-run` takes no launch JSON and defaults
`SDL_VIDEODRIVER` to `dummy`: a hybrid plugin draws nothing on screen.

## The bridge in libpdl

The behaviour follows webOS 3.0.5's libpdl:

- Handlers registered with `PDL_RegisterJSHandler` run at once on libpdl's own
  thread, and their `PDL_JSReply` goes back to the page.
- Polling handlers (`PDL_RegisterPollingJSHandler`) are queued and the page
  gets an empty reply at once. An `SDL_USEREVENT` with code `PDL_PENDING_JS`
  tells the plugin to run them with `PDL_HandleJSCalls`.
- Nothing can be registered after `PDL_JSRegistrationComplete` (`PDL_ESTATE`),
  and nothing is called before it. That call is what tells the page the
  plugin is ready.
- When pdk-hybridd goes away, which happens when the page has closed, the
  plugin gets `SDL_QUIT`.

The plugin's stdout and stderr go to `<log dir>/pdk-hybrid-<appId>.log`. Set
`PDL_DEBUG` to trace the bridge there.

### The wire (`src/hybrid_wire.h`)

A message is a list of strings: `u32 size of the rest`, `u32 count`, then for
each string `u32 length` and its bytes. All numbers are little-endian. A string
holding a NUL is refused. A message is at most 16 MiB and 4096 strings.

| from | message |
|---|---|
| pdk-hybridd | `call <id> <function> <arg>...` |
| plugin | `ready <function>...` |
| plugin | `reply <id> <0, or 1 for an exception> <text>` |
| plugin | `calljs <function> <arg>...` |

Text from the plugin that is not valid UTF-8 reaches the page with U+FFFD in
place of each bad sequence. An argument from the page ends at a NUL.

## System V shared memory

Most LuneOS phone kernels are Android kernels built without
`CONFIG_SYSVIPC`, so `shmget()` and the rest fail with `ENOSYS`.
`src/sysv_shm.c`, linked into libpdl, emulates them when `PDK_SYSV_SHM` is
set:

- A keyed segment is the file `/dev/shm/pdk-sysv-<key & 0x7fffffff>`, mapped
  shared, so it works across `fork` and `exec`.
- Each call goes to the C library first and is emulated only when that fails
  with `ENOSYS`.
- libPmLogLib's own calls are never emulated: its locking expects `shmget()`
  to fail.
- Not emulated: `IPC_PRIVATE`, `shmat()` at a given address, and `shmctl()`
  other than `IPC_STAT` and `IPC_RMID`.

`pdk-run` sets `PDK_SYSV_SHM` for Advanced Chess (`com.vocshopgames.chess`).
Its stockfish plugin keeps the engine's state in three segments. At each
launch, `pdk-run` removes segments that no process maps.

## Known title issues

- **Advanced Chess:** when a saved game is resumed, the computer does not
  move. Starting a new game works. The app's own `plugin_result_init` sets
  its "engine running" flag to 0 only when the engine is not yet ready at its
  first poll. On a fast device the engine is already ready, the flag stays
  set, and the app never asks for a move.

## Tests

`make test` runs `test_pdl_js` (the bridge against a page simulated in the
test), `tests/test_hybridd.py` (the daemon against `tests/hybrid_fake_plugin.c`)
and `test_sysv_shm` (each case in a child whose seccomp filter makes the SysV
calls fail with `ENOSYS`). `make test-hybrid-page` runs `hybrid.js` in
headless Chromium against the daemon. It needs Chromium, so it is not part
of `make test`.
