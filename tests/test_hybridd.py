#!/usr/bin/env python3
"""pdk-hybridd, end to end on the host: the daemon, a pdk-run that starts
tests/hybrid_fake_plugin (on the real libpdl bridge), and a page's requests.

    python3 tests/test_hybridd.py <pdk-hybridd> <fake_plugin>
"""
import http.client
import json
import os
import shutil
import signal
import socket
import subprocess
import sys
import tempfile
import time
import unittest
import urllib.parse

DAEMON, PLUGIN = (os.path.abspath(a) for a in sys.argv[1:3])
APP = "com.example.hybrid"
REF = "file://%s-webos/index.html" % APP


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


def form(**kw):
    parts = []
    for k, v in kw.items():
        for x in (v if isinstance(v, list) else [v]):
            parts.append("%s=%s" % (k, urllib.parse.quote(str(x), safe="")))
    return "&".join(parts)


class Events:
    """The page's event stream, read off a raw socket."""

    def __init__(self, port, ident, referer=REF):
        self.s = socket.create_connection(("127.0.0.1", port), timeout=10)
        self.s.sendall(("GET /events?id=%s HTTP/1.1\r\nHost: x\r\nReferer: %s\r\n\r\n"
                        % (ident, referer)).encode())
        self.buf = b""
        self.head = None

    def _fill(self, timeout):
        self.s.settimeout(timeout)
        got = self.s.recv(65536)
        if not got:
            raise EOFError
        self.buf += got

    def status_line(self, timeout=10):
        while b"\r\n\r\n" not in self.buf:
            self._fill(timeout)
        head, self.buf = self.buf.split(b"\r\n\r\n", 1)
        self.head = head.decode()
        return self.head.split("\r\n")[0]

    def next(self, timeout=10):
        if self.head is None:
            self.status_line(timeout)
        while True:
            while b"\n\n" not in self.buf:
                self._fill(timeout)
            block, self.buf = self.buf.split(b"\n\n", 1)
            for line in block.decode().split("\n"):
                if line.startswith("data: "):
                    return json.loads(line[6:])

    def close(self):
        self.s.close()


class Hybridd(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="hybridd-")
        self.apps = os.path.join(self.tmp, "apps")
        self.app = os.path.join(self.apps, APP)
        os.makedirs(os.path.join(self.app, "bin"))
        with open(os.path.join(self.app, "appinfo.json"), "w") as f:
            json.dump({"id": APP, "type": "web", "plug-ins": True}, f)
        for exe in ("plugin", "bin/plugin2"):
            shutil.copy(PLUGIN, os.path.join(self.app, exe))
        other = os.path.join(self.apps, "com.example.plain")
        os.makedirs(other)
        with open(os.path.join(other, "appinfo.json"), "w") as f:
            json.dump({"id": "com.example.plain", "type": "web"}, f)
        shutil.copy(PLUGIN, os.path.join(other, "plugin"))
        os.symlink("/bin/sh", os.path.join(self.app, "escape"))
        self.run_ = os.path.join(self.tmp, "pdk-run")
        with open(self.run_, "w") as f:
            # what pdk-run does that matters here: cd to the app, run the
            # binary named relative to it, with the rest as its arguments
            f.write('#!/bin/sh\nd=$1; b=$2; shift 2\ncd "$d" || exit 1\n'
                    'echo "$$" > "$PIDFILE"\nexec "./$b" "$b" "$@"\n')
        os.chmod(self.run_, 0o755)
        self.pidfile = os.path.join(self.tmp, "pid")
        self.port = free_port()
        self.start_daemon()

    def start_daemon(self, *extra):
        env = dict(os.environ, PIDFILE=self.pidfile)
        self.d = subprocess.Popen([DAEMON, "--port", str(self.port), "--pdk-run", self.run_,
                                   "--apps", self.apps, "--log-dir", self.tmp, "--grace", "1",
                                   "--first-grace", "3", "--call-timeout", "2", *extra],
                                  env=env, stderr=subprocess.PIPE)
        for _ in range(100):
            try:
                socket.create_connection(("127.0.0.1", self.port), timeout=1).close()
                return
            except OSError:
                time.sleep(0.05)
        self.fail("daemon did not listen")

    def tearDown(self):
        self.d.send_signal(signal.SIGTERM)
        try:
            self.d.wait(5)
        except subprocess.TimeoutExpired:
            self.d.kill()
        self.d.stderr.close()
        shutil.rmtree(self.tmp)

    def req(self, method, path, body="", referer=REF, headers=None):
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=15)
        h = {"Content-Type": "text/plain"}
        if referer is not None:
            h["Referer"] = referer
        h.update(headers or {})
        c.request(method, path, body=body.encode() if isinstance(body, str) else body, headers=h)
        r = c.getresponse()
        data = r.read()
        c.close()
        try:
            return r.status, json.loads(data) if data else None, r
        except ValueError:
            return r.status, data, r

    def start(self, exe="plugin", **kw):
        st, body, _ = self.req("POST", "/start", form(exe=exe, **kw))
        self.assertEqual(st, 200, body)
        return body["id"]

    def ready(self, ident):
        ev = Events(self.port, ident)
        self.assertEqual(ev.status_line(), "HTTP/1.1 200 OK")
        self.assertIn("text/event-stream", ev.head)
        self.assertEqual(ev.next(), {"t": "status", "v": "connected"})
        r = ev.next()
        self.assertEqual(r["t"], "ready")
        return ev, r["names"]

    def call(self, ident, fn, *args, referer=REF):
        st, body, _ = self.req("POST", "/call?id=" + ident, form(fn=fn, a=list(args)), referer=referer)
        return st, body

    def plugin_pid(self):
        for _ in range(100):
            try:
                with open(self.pidfile) as f:
                    text = f.read().strip()
            except FileNotFoundError:
                text = ""
            if text:
                return int(text)
            time.sleep(0.05)
        self.fail("no plugin pid")

    def alive(self, pid):
        try:
            os.kill(pid, 0)
        except ProcessLookupError:
            return False
        # a zombie the daemon has not reaped yet is gone too
        try:
            with open("/proc/%d/stat" % pid) as f:
                return f.read().split()[2] != "Z"
        except OSError:
            return False

    def gone_within(self, pid, seconds):
        end = time.time() + seconds
        while time.time() < end:
            if not self.alive(pid):
                return True
            time.sleep(0.1)
        return False

    def test_bad_flags_are_refused(self):
        for args in (["--port", "0x10"], ["--port", "70000"], ["--grace", "1s"], ["--call-timeout", "0"],
                     ["--first-grace", ""], ["--nope"]):
            r = subprocess.run([DAEMON, *args], capture_output=True, timeout=10)
            self.assertEqual(r.returncode, 2, args)

    # --- who may start what --------------------------------------------------
    def test_start_needs_a_web_apps_page(self):
        for ref in (None, "https://example.com/", "file:///media/x", "file://-webos/",
                    "file://a b-webos/", "file://..-webos/", "file://com.example.hybrid/"):
            st, body, _ = self.req("POST", "/start", form(exe="plugin"), referer=ref)
            self.assertEqual(st, 403, ref)

    def test_app_ids_are_checked_themselves(self):
        # each of these would find a plugin-declaring folder if let through
        def plugin_app(d):
            os.makedirs(d, exist_ok=True)
            with open(os.path.join(d, "appinfo.json"), "w") as f:
                json.dump({"plug-ins": True}, f)
            shutil.copy(PLUGIN, os.path.join(d, "plugin"))
        plugin_app(self.tmp)                                # "..": the apps' parent
        plugin_app(os.path.join(self.apps, "a b"))          # not an app id
        plugin_app(os.path.join(self.apps, "com.e"))        # "com.example" less "-webos"'s length
        plugin_app(os.path.join(self.apps, "-x"))
        for ref in ("file://..-webos/", "file://a b-webos/", "file://com.example/", "file://-x-webos/"):
            st, _, _ = self.req("POST", "/start", form(exe="plugin"), referer=ref)
            self.assertEqual(st, 403, ref)
        st, _, _ = self.req("POST", "/start", form(exe="plugin"), referer="file://com.e-webos/")
        self.assertEqual(st, 200)

    def test_only_apps_that_declare_plugins(self):
        st, _, _ = self.req("POST", "/start", form(exe="plugin"), referer="file://com.example.plain-webos/")
        self.assertEqual(st, 403)
        st, _, _ = self.req("POST", "/start", form(exe="plugin"), referer="file://com.example.absent-webos/")
        self.assertEqual(st, 403)

    def test_only_files_in_the_apps_folder(self):
        # "/plugin" is in the app's folder, but a plugin is named relative to it
        for exe in ("../com.example.plain/plugin", "/bin/sh", "/plugin", "nosuch", "escape", "bin", ""):
            st, _, _ = self.req("POST", "/start", form(exe=exe))
            self.assertEqual(st, 404, exe)
        st, _, _ = self.req("POST", "/start", form(param="x"))
        self.assertEqual(st, 404)

    def test_bad_forms(self):
        st, _, _ = self.req("POST", "/start", "exe=%zz")
        self.assertEqual(st, 400)
        st, _, _ = self.req("POST", "/start", "&".join(["param=x"] * 100))
        self.assertEqual(st, 400)
        st, _, _ = self.req("POST", "/start", "x", headers={"Content-Length": "999999999999"})
        self.assertEqual(st, 413)

    def test_huge_headers(self):
        st, _, _ = self.req("POST", "/start", form(exe="plugin"), headers={"X-Big": "a" * 20000})
        self.assertEqual(st, 431)

    def test_preflight(self):
        st, _, r = self.req("OPTIONS", "/call?id=x", referer=None)
        self.assertEqual(st, 204)
        self.assertEqual(r.getheader("Access-Control-Allow-Origin"), "*")

    def test_unknown_requests(self):
        st, _, _ = self.req("GET", "/nothing")
        self.assertEqual(st, 404)
        st, _, _ = self.req("POST", "/call?id=" + "0" * 32, form(fn="echo"))
        self.assertEqual(st, 404)

    # --- calls ---------------------------------------------------------------------
    def test_ready_then_calls(self):
        ident = self.start()
        self.assertRegex(ident, "^[0-9a-f]{32}$")
        ev, names = self.ready(ident)
        self.assertEqual(names, ["echo", "boom", "slow", "callme", "argv", "env", "bytes", "badutf", "quit"])
        self.assertEqual(self.call(ident, "echo", "a", "b c", "é", "&=%+"), (200, {"r": "a|b c|é|&=%+"}))
        self.assertEqual(self.call(ident, "echo"), (200, {"r": ""}))
        self.assertEqual(self.call(ident, "boom"), (200, {"x": "boom"}))
        self.assertEqual(self.call(ident, "nosuch"), (200, {"r": ""}))
        self.assertEqual(self.call(ident, "bytes"), (200, {"r": "�|é|\"|\\|\n"}))
        F = "\ufffd"
        self.assertEqual(self.call(ident, "badutf"),
                         (200, {"r": "|".join([F, F * 2, F * 3, F * 4, F * 3, "\u20ac", F * 2])}))
        ev.close()

    def test_a_nul_ends_an_argument(self):
        ident = self.start()
        ev, _ = self.ready(ident)
        st, body, _ = self.req("POST", "/call?id=" + ident, "fn=echo&a=ab%00cd&a=e")
        self.assertEqual((st, body), (200, {"r": "ab|e"}))
        ev.close()

    def test_call_before_ready(self):
        os.environ["FAKE_DELAY_MS"] = "1500"
        try:
            self.d.send_signal(signal.SIGTERM)
            self.d.wait(5)
            self.d.stderr.close()
            self.start_daemon()
            ident = self.start()
            ev = Events(self.port, ident)
            self.assertEqual(ev.next(), {"t": "status", "v": "connected"})
            self.assertEqual(self.call(ident, "echo", "x"), (200, {"x": "plugin not ready"}))
            self.assertEqual(ev.next()["t"], "ready")
            self.assertEqual(self.call(ident, "echo", "x"), (200, {"r": "x"}))
            ev.close()
        finally:
            del os.environ["FAKE_DELAY_MS"]

    def test_another_app_can_not_use_the_id(self):
        ident = self.start()
        ev, _ = self.ready(ident)
        other = "file://com.example.plain-webos/"
        self.assertEqual(self.call(ident, "echo", "x", referer=other)[0], 404)
        st, _, _ = self.req("POST", "/stop?id=" + ident, referer=other)
        self.assertEqual(st, 404)
        self.assertEqual(self.call(ident, "echo", "x"), (200, {"r": "x"}))
        ev.close()

    def test_plugin_calls_the_page(self):
        ident = self.start()
        ev, _ = self.ready(ident)
        self.assertEqual(self.call(ident, "callme", "cb", "1", "two"), (200, {"r": "called"}))
        self.assertEqual(ev.next(), {"t": "call", "fn": "cb", "args": ["1", "two"]})
        self.assertEqual(self.call(ident, "callme", "none"), (200, {"r": "called"}))
        self.assertEqual(ev.next(), {"t": "call", "fn": "none", "args": []})
        ev.close()

    def test_params_size_and_environment(self):
        ident = self.start(exe="bin/plugin2", param=["one", "{\"a\":1}", ""], width=320, height=0)
        ev, _ = self.ready(ident)
        self.assertEqual(self.call(ident, "argv"), (200, {"r": "bin/plugin2|one|{\"a\":1}|"}))
        self.assertEqual(self.call(ident, "env", "PDK_HYBRID_WIDTH"), (200, {"r": "320"}))
        self.assertEqual(self.call(ident, "env", "PDK_HYBRID_HEIGHT"), (200, {"r": "0"}))
        self.assertEqual(self.call(ident, "env", "PDK_HYBRID"), (200, {"r": "1"}))
        # the bridge socket is the plugin's alone: not handed further down
        self.assertEqual(self.call(ident, "env", "PDL_HYBRID_FD")[1]["r"].isdigit(), True)
        ev.close()

    def test_a_slow_call_times_out(self):
        ident = self.start()
        ev, _ = self.ready(ident)
        t = time.time()
        self.assertEqual(self.call(ident, "slow", "4000"), (200, {"x": "PDK plugin did not answer"}))
        self.assertLess(time.time() - t, 3.9)
        # the plugin answers late; that answer has nowhere to go, the next call does
        time.sleep(2.5)
        self.assertEqual(self.call(ident, "echo", "after"), (200, {"r": "after"}))
        ev.close()

    def test_calls_from_two_connections_at_once(self):
        ident = self.start()
        ev, _ = self.ready(ident)
        import threading
        out = {}

        def slow():
            out["slow"] = self.call(ident, "slow", "800")

        t = threading.Thread(target=slow)
        t.start()
        time.sleep(0.2)
        # immediate handlers run on libpdl's one thread: this one waits its turn
        self.assertEqual(self.call(ident, "echo", "x"), (200, {"r": "x"}))
        t.join()
        self.assertEqual(out["slow"], (200, {"r": "slept"}))
        ev.close()

    # --- lifecycle ------------------------------------------------------------------
    def test_the_plugin_exits(self):
        ident = self.start()
        ev, _ = self.ready(ident)
        self.assertEqual(self.call(ident, "quit"), (200, {"x": "PDK plugin has gone"}))
        self.assertEqual(ev.next(), {"t": "status", "v": "disconnected"})
        self.assertEqual(self.call(ident, "echo"), (200, {"x": "PDK plugin has gone"}))
        ev.close()

    def test_page_gone_stops_the_plugin(self):
        ident = self.start()
        ev, _ = self.ready(ident)
        pid = self.plugin_pid()
        self.assertTrue(self.alive(pid))
        ev.close()
        self.assertTrue(self.gone_within(pid, 6))

    def test_a_page_that_comes_back_in_time_keeps_it(self):
        ident = self.start()
        ev, _ = self.ready(ident)
        pid = self.plugin_pid()
        ev.close()
        ev2 = Events(self.port, ident)
        self.assertEqual(ev2.status_line(), "HTTP/1.1 200 OK")
        time.sleep(2.5)
        self.assertTrue(self.alive(pid))
        self.assertEqual(self.call(ident, "echo", "x"), (200, {"r": "x"}))
        ev2.close()

    def test_events_kept_for_a_page_that_comes_back(self):
        ident = self.start()
        ev, _ = self.ready(ident)
        ev.close()
        self.assertEqual(self.call(ident, "callme", "late", "z"), (200, {"r": "called"}))
        ev2 = Events(self.port, ident)
        self.assertEqual(ev2.next(), {"t": "call", "fn": "late", "args": ["z"]})
        ev2.close()

    def test_never_opened_stream_stops_the_plugin(self):
        self.start()
        pid = self.plugin_pid()
        self.assertTrue(self.alive(pid))
        self.assertTrue(self.gone_within(pid, 8))

    def test_stop(self):
        ident = self.start()
        ev, _ = self.ready(ident)
        pid = self.plugin_pid()
        st, _, _ = self.req("POST", "/stop?id=" + ident)
        self.assertEqual(st, 200)
        self.assertTrue(self.gone_within(pid, 5))
        self.assertEqual(ev.next(), {"t": "status", "v": "disconnected"})
        ev.close()

    def test_limit_per_app(self):
        streams = []
        for _ in range(8):
            ident = self.start()
            streams.append(self.ready(ident)[0])
        st, _, _ = self.req("POST", "/start", form(exe="plugin"))
        self.assertEqual(st, 503)
        for s in streams:
            s.close()

    def test_daemon_stopped_stops_plugins(self):
        ident = self.start()
        ev, _ = self.ready(ident)
        pid = self.plugin_pid()
        self.d.send_signal(signal.SIGTERM)
        self.d.wait(5)
        self.assertTrue(self.gone_within(pid, 5))
        ev.close()
        self.start_daemon()


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]] + sys.argv[3:], verbosity=1)
