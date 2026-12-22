#!/usr/bin/env python3
"""Host tests for tools/installer/pdk-install, the on-device installer.

luna-send and uname are replaced by scripts on PATH: the fake luna-send keeps
the system preferences in a JSON file and records every call, so a test can
see the prompt, the toasts and the dashboard launch. The downloads are small
.debs and tarballs from test_assemble.py, served as local files.

    python3 -I tests/test_pdk_install.py
"""

import hashlib
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, HERE)
import test_assemble as T  # noqa: E402  (the fixture builders)

INSTALLER = os.path.join(HERE, "..", "tools", "installer", "pdk-install")
ASSEMBLE = os.path.join(HERE, "..", "tools", "pdk-sysroot-assemble")

FAKE_LUNA = r'''#!/usr/bin/env python3
import json, os, sys
prefs_file, calls_file = os.environ["FAKE_PREFS"], os.environ["FAKE_CALLS"]
args = [a for a in sys.argv[1:] if a not in ("-n", "1", "-f")]
uri, payload = args[0], json.loads(args[1]) if len(args) > 1 else {}
with open(calls_file, "a") as f:
    f.write(json.dumps({"uri": uri, "payload": payload}) + "\n")
prefs = json.load(open(prefs_file)) if os.path.exists(prefs_file) else {}
if uri.endswith("/getPreferences"):
    print(json.dumps({k: prefs[k] for k in payload.get("keys", []) if k in prefs} | {"returnValue": True}))
elif uri.endswith("/setPreferences"):
    prefs.update(payload)
    json.dump(prefs, open(prefs_file, "w"))
    print('{"returnValue": true}')
elif uri.endswith("/createAlert"):
    print('{"returnValue": true, "alertId": "a1"}')
elif uri.endswith("/getStatus"):
    print(os.environ.get("FAKE_NET") or '{"returnValue": true, "wifi": {"state": "connected"}}')
else:
    print('{"returnValue": true}')
'''


def sha(b):
    return hashlib.sha256(b).hexdigest()


class InstallerCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="pdk-install-test.")
        self.addCleanup(shutil.rmtree, self.tmp)
        self.bin = self.p("bin")
        os.makedirs(self.bin)
        self.script("luna-send", FAKE_LUNA)
        self.script("uname", "#!/bin/sh\necho armv7l\n")
        # the downloads
        compat = T.deb_bytes([(f"./usr/lib/{T.A.MA}/sdl12-compat/libSDL-1.2.so.1.2.60", b"compat")])
        pool = "pool/main/s/sdl12-compat/libsdl1.2-compat_1.2.60-1_armel.deb"
        self.put("mirror/" + pool, compat)
        self.put("lock", (f"snapshot 20260711T101637Z\nlibsdl1.2-compat 1.2.60-1 {len(compat)} "
                          f"{sha(compat)} {pool}\n").encode())
        self.overlay = T.tar_bytes([("usr/lib/libPiranha.so", b"palm")])
        self.put("overlay.tar.xz", self.overlay)
        self.shims = self.shims_tar(b"pdl 1")
        self.dest = self.p("var/lib/pdk")
        self.write_conf()

    # --- fixtures
    def p(self, *a):
        return os.path.join(self.tmp, *a)

    def put(self, rel, data):
        os.makedirs(os.path.dirname(self.p(rel)), exist_ok=True)
        with open(self.p(rel), "wb") as f:
            f.write(data)

    def script(self, name, text):
        path = os.path.join(self.bin, name)
        with open(path, "w") as f:
            f.write(text)
        os.chmod(path, 0o755)

    def shims_tar(self, pdl):
        t = T.tar_bytes([("pdk-run", b"#!/bin/sh\n"), ("sysroot/usr/lib/libpdl.so", pdl),
                         ("sysroot/usr/lib/libSDL-1.2.so.0", b"shim"), ("sysroot/usr/lib/libGLES_CM.so", b"gles")])
        self.put("shims.tar.xz", t)
        return t

    def write_conf(self, **kw):
        conf = {"PDK_DEST": self.dest, "PDK_ASSEMBLE": os.path.join(self.bin, "assemble"), "PDK_LOCK": self.p("lock"),
                "PDK_OVERLAY_URL": self.p("overlay.tar.xz"), "PDK_OVERLAY_SHA256": sha(self.overlay),
                "PDK_OVERLAY_SIZE": str(len(self.overlay)),
                "PDK_SHIMS_URL": "file://" + self.p("shims.tar.xz"), "PDK_SHIMS_SHA256": sha(self.shims),
                "PDK_SHIMS_SIZE": str(len(self.shims))}
        conf.update(kw)
        with open(self.p("sources.conf"), "w") as f:
            f.write("".join(f"{k}='{v}'\n" for k, v in conf.items()))
        # the assembler, pointed at the test mirror
        self.script("assemble", f'#!/bin/sh\nexec python3 -I {ASSEMBLE} --mirror file://{self.p("mirror")} "$@"\n')

    def prefs(self, **kw):
        with open(self.p("prefs.json"), "w") as f:
            json.dump(kw, f)

    def run_installer(self):
        if os.path.exists(self.p("calls")):
            os.unlink(self.p("calls"))
        env = dict(os.environ, PATH=self.bin + ":" + os.environ["PATH"], PDK_SOURCES=self.p("sources.conf"),
                   PDK_RUN=self.p("run"), FAKE_PREFS=self.p("prefs.json"), FAKE_CALLS=self.p("calls"))
        r = subprocess.run(["sh", INSTALLER], env=env, capture_output=True, text=True, timeout=120, check=False)
        calls = []
        if os.path.exists(self.p("calls")):
            with open(self.p("calls")) as f:
                calls = [json.loads(l) for l in f]
        return r, calls

    @staticmethod
    def methods(calls):
        return [c["uri"].rsplit("/", 1)[-1] for c in calls]

    def toasts(self, calls):
        return [c["payload"]["message"] for c in calls if c["uri"].endswith("/createToast")]

    def installed_pdl(self):
        with open(os.path.join(self.dest, "sysroot/usr/lib/libpdl.so"), "rb") as f:
            return f.read()

    # --- the cases
    def test_not_opted_in(self):
        self.prefs()
        r, calls = self.run_installer()
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertNotIn("createAlert", self.methods(calls))
        self.assertFalse(os.path.exists(self.dest))

    def test_waits_for_the_shared_confirmation(self):
        # The one prompt for all the proprietary extras is extras-confirm's job,
        # not this installer's. Opted in but not yet confirmed, it neither
        # prompts nor downloads: it waits for pdkDownloadConfirmed.
        self.prefs(enableLegacyPdk=True)
        r, calls = self.run_installer()
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertNotIn("createAlert", self.methods(calls))
        self.assertIn("waiting", r.stdout)
        self.assertFalse(os.path.exists(self.dest))

    def test_installs_then_nothing_to_do(self):
        self.prefs(enableLegacyPdk=True, pdkDownloadConfirmed=True)
        r, calls = self.run_installer()
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(self.installed_pdl(), b"pdl 1")
        self.assertIn("launch", self.methods(calls))
        self.assertEqual(self.toasts(calls), ["Legacy webOS games are ready to install and play."])
        with open(self.p("run/progress.json")) as f:
            self.assertEqual(json.load(f)["state"], "done")
        self.assertFalse(os.path.exists(self.p("run/lock")))
        r, calls = self.run_installer()
        self.assertIn("already installed", r.stdout)
        self.assertNotIn("launch", self.methods(calls))

    def test_an_update_installs_without_asking(self):
        self.prefs(enableLegacyPdk=True, pdkDownloadConfirmed=True)
        self.assertEqual(self.run_installer()[0].returncode, 0)
        self.prefs(enableLegacyPdk=True)          # the confirmation is gone
        self.shims = self.shims_tar(b"pdl 2")
        self.write_conf()
        r, calls = self.run_installer()
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertNotIn("createAlert", self.methods(calls))
        self.assertEqual(self.installed_pdl(), b"pdl 2")
        self.assertEqual(self.toasts(calls), ["Legacy webOS game support was updated."])

    def test_a_failed_download_keeps_the_install(self):
        self.prefs(enableLegacyPdk=True, pdkDownloadConfirmed=True)
        self.assertEqual(self.run_installer()[0].returncode, 0)
        self.write_conf(PDK_SHIMS_SHA256="c" * 64)
        r, calls = self.run_installer()
        self.assertEqual(r.returncode, 75)
        self.assertIn("Check your connection", self.toasts(calls)[0])
        self.assertEqual(self.installed_pdl(), b"pdl 1")
        with open(self.p("run/progress.json")) as f:
            self.assertEqual(json.load(f)["state"], "failed")
        self.assertFalse(os.path.exists(self.p("run/lock")))

    def test_one_at_a_time(self):
        self.prefs(enableLegacyPdk=True, pdkDownloadConfirmed=True)
        os.makedirs(self.p("run/lock"))
        r, _ = self.run_installer()
        self.assertEqual(r.returncode, 0)
        self.assertIn("already running", r.stdout)
        self.assertFalse(os.path.exists(self.dest))

    def test_no_arm_and_no_qemu(self):
        self.script("uname", "#!/bin/sh\necho x86_64\n")
        self.prefs(enableLegacyPdk=True, pdkDownloadConfirmed=True)
        env_path = self.bin + ":/usr/bin:/bin"
        if shutil.which("qemu-arm", path=env_path) or shutil.which("qemu-arm-static", path=env_path):
            self.skipTest("this host has qemu-arm")
        r, _ = self.run_installer()
        self.assertEqual(r.returncode, 0)
        self.assertIn("cannot run 32-bit ARM", r.stdout)
        self.assertFalse(os.path.exists(self.dest))

    def test_image_without_sources(self):
        self.prefs(enableLegacyPdk=True, pdkDownloadConfirmed=True)
        self.write_conf(PDK_SHIMS_URL="")
        r, _ = self.run_installer()
        self.assertEqual(r.returncode, 0)
        self.assertIn("does not say where", r.stdout)

    # --- retries: exit status 75 has the unit run it again later
    def retry_file(self):
        with open(self.p("run/retry")) as f:
            return f.read().split()

    def with_net(self, net):
        os.environ["FAKE_NET"] = json.dumps(net)
        self.addCleanup(os.environ.pop, "FAKE_NET", None)

    WIFI = {"isInternetConnectionAvailable": True, "wifi": {"state": "connected"}, "wan": {"connected": True}}
    MOBILE = {"isInternetConnectionAvailable": True, "wifi": {"state": "disconnected"}, "wan": {"connected": True}}
    OFFLINE = {"isInternetConnectionAvailable": False, "wifi": {"state": "disconnected"}, "wan": {"connected": False}}

    def test_a_dropped_download_is_tried_again(self):
        self.prefs(enableLegacyPdk=True, pdkDownloadConfirmed=True)
        self.with_net(self.WIFI)
        self.write_conf(PDK_SHIMS_URL="file://" + self.p("gone.tar.xz"))
        r, calls = self.run_installer()
        self.assertEqual(r.returncode, 75, r.stdout + r.stderr)
        self.assertEqual(len(self.toasts(calls)), 1)
        self.assertEqual(self.retry_file(), ["1", "wifi"])
        r, calls = self.run_installer()
        self.assertEqual(r.returncode, 75)
        self.assertEqual(self.toasts(calls), [], "one toast, not one per try")
        self.write_conf()
        r, calls = self.run_installer()
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertEqual(len(self.toasts(calls)), 1)
        self.assertFalse(os.path.exists(self.p("run/retry")))

    def test_a_retry_does_not_move_to_mobile_data(self):
        self.prefs(enableLegacyPdk=True, pdkDownloadConfirmed=True)
        self.with_net(self.WIFI)
        self.write_conf(PDK_SHIMS_URL="file://" + self.p("gone.tar.xz"))
        self.assertEqual(self.run_installer()[0].returncode, 75)
        self.write_conf()
        self.with_net(self.MOBILE)
        r, calls = self.run_installer()
        self.assertEqual(r.returncode, 75)
        self.assertNotIn("launch", self.methods(calls))
        self.assertIn("waiting for Wi-Fi", r.stdout)
        self.with_net(self.WIFI)
        self.assertEqual(self.run_installer()[0].returncode, 0)

    def test_a_retry_on_mobile_data_that_was_agreed_to(self):
        self.prefs(enableLegacyPdk=True, pdkDownloadConfirmed=True)
        self.with_net(self.MOBILE)
        self.write_conf(PDK_SHIMS_URL="file://" + self.p("gone.tar.xz"))
        self.assertEqual(self.run_installer()[0].returncode, 75)
        self.write_conf()
        self.assertEqual(self.run_installer()[0].returncode, 0)

    def test_offline_waits_in_silence(self):
        self.prefs(enableLegacyPdk=True, pdkDownloadConfirmed=True)
        self.with_net(self.OFFLINE)
        for _ in range(3):
            r, calls = self.run_installer()
            self.assertEqual(r.returncode, 75)
            self.assertEqual(self.toasts(calls), [])
            self.assertNotIn("launch", self.methods(calls))
        self.assertEqual(self.retry_file()[0], "0", "being offline is not a failed try")
        self.with_net(self.WIFI)
        self.assertEqual(self.run_installer()[0].returncode, 0)

    def test_gives_up_in_the_end(self):
        self.prefs(enableLegacyPdk=True, pdkDownloadConfirmed=True)
        self.with_net(self.WIFI)
        self.write_conf(PDK_SHIMS_URL="file://" + self.p("gone.tar.xz"))
        os.makedirs(self.p("run"))
        with open(self.p("run/retry"), "w") as f:
            f.write("9 wifi\n")
        self.assertEqual(self.run_installer()[0].returncode, 1)
        self.assertFalse(os.path.exists(self.p("run/retry")))


if __name__ == "__main__":
    unittest.main(verbosity=1)
