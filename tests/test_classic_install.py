#!/usr/bin/env python3
"""Host tests for tools/installer/classic-install and classic-setup.

luna-send is replaced by a script on PATH: it keeps the system preferences in
a JSON file, records every call, and plays appinstalld for the install call
(FAKE_INSTALL says how that ends). The package is a few bytes in a local
file.

    python3 -I tests/test_classic_install.py
"""

import hashlib
import json
import os
import shutil
import subprocess
import tempfile
import time
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
INSTALLER = os.path.join(HERE, "..", "tools", "installer", "classic-install")
IFENABLED = os.path.join(HERE, "..", "tools", "installer", "classic-install-ifenabled")
SETUP = os.path.join(HERE, "..", "tools", "installer", "classic-setup")

FAKE_LUNA = r'''#!/usr/bin/env python3
import hashlib, json, os, sys, time
prefs_file, calls_file = os.environ["FAKE_PREFS"], os.environ["FAKE_CALLS"]
args = [a for a in sys.argv[1:] if a not in ("-n", "1", "-f", "-i")]
uri, payload = args[0], json.loads(args[1]) if len(args) > 1 else {}
if uri.endswith("/install"):
    with open(payload["ipkUrl"], "rb") as f:
        payload["seen"] = hashlib.sha256(f.read()).hexdigest()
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
    print('{"returnValue": true, "wifi": {"state": "connected"}}')
elif uri.endswith("/install"):
    how = os.environ.get("FAKE_INSTALL", "ok")
    if how == "refused":
        print('{"returnValue": false, "errorText": "no such package"}', flush=True)
        sys.exit(0)
    print('{"returnValue": true, "subscribed": true}', flush=True)
    print('not json', flush=True)
    print('{"statusValue": 264, "details": {"state": "ipk parsing"}}', flush=True)
    if how == "ok":
        print('{"statusValue": 30, "details": {"state": "installed"}}', flush=True)
    elif how == "failed":
        print('{"statusValue": 25, "details": {"state": "install failed", "errorCode": -5}}', flush=True)
    time.sleep(30)      # a subscription stays open: the caller must not wait for its end
else:
    print('{"returnValue": true}')
'''


def sha(b):
    return hashlib.sha256(b).hexdigest()


class Case(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="classic-install-test.")
        self.addCleanup(shutil.rmtree, self.tmp)
        self.bin = self.p("bin")
        os.makedirs(self.bin)
        self.script("luna-send", FAKE_LUNA)
        self.script("setup", f'#!/bin/sh\nexec python3 -I {SETUP} --timeout "${{FAKE_TIMEOUT:-20}}" "$@"\n')
        self.script("pdk-run", "#!/bin/sh\n")
        self.ipk = self.put("classic.ipk", b"classic 1")
        self.dir = self.p("var/lib/classic")
        self.write_conf()

    def p(self, *a):
        return os.path.join(self.tmp, *a)

    def put(self, rel, data):
        with open(self.p(rel), "wb") as f:
            f.write(data)
        return data

    def script(self, name, text):
        path = os.path.join(self.bin, name)
        with open(path, "w") as f:
            f.write(text)
        os.chmod(path, 0o755)

    def write_conf(self, **kw):
        conf = {"CLASSIC_DIR": self.dir, "CLASSIC_SETUP": os.path.join(self.bin, "setup"),
                "CLASSIC_URL": "file://" + self.p("classic.ipk"), "CLASSIC_SHA256": sha(self.ipk),
                "CLASSIC_SIZE": str(len(self.ipk)), "CLASSIC_PDK_RUN": os.path.join(self.bin, "pdk-run")}
        conf.update(kw)
        with open(self.p("sources.conf"), "w") as f:
            f.write("".join(f"{k}='{v}'\n" for k, v in conf.items()))

    def prefs(self, **kw):
        with open(self.p("prefs.json"), "w") as f:
            json.dump(kw, f)

    def run_script(self, script=INSTALLER, **env):
        if os.path.exists(self.p("calls")):
            os.unlink(self.p("calls"))
        env = dict(os.environ, PATH=self.bin + ":" + os.environ["PATH"], CLASSIC_SOURCES=self.p("sources.conf"),
                   CLASSIC_RUN=self.p("run"), CLASSIC_DIR=self.dir, FAKE_PREFS=self.p("prefs.json"),
                   FAKE_CALLS=self.p("calls"), **env)
        r = subprocess.run(["sh", script], env=env, capture_output=True, text=True, timeout=120, check=False)
        calls = []
        if os.path.exists(self.p("calls")):
            with open(self.p("calls")) as f:
                calls = [json.loads(l) for l in f]
        return r, calls

    @staticmethod
    def methods(calls):
        return [c["uri"].rsplit("/", 1)[-1] for c in calls]

    @staticmethod
    def toasts(calls):
        return [c["payload"]["message"] for c in calls if c["uri"].endswith("/createToast")]

    @staticmethod
    def installs(calls):
        return [c["payload"] for c in calls if c["uri"].endswith("/install")]

    def record(self):
        with open(os.path.join(self.dir, "installed.json")) as f:
            return json.load(f)

    def state(self):
        with open(self.p("run/progress.json")) as f:
            return json.load(f)["state"]

    # --- the cases
    def test_not_opted_in(self):
        self.prefs()
        r, calls = self.run_script()
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertNotIn("createAlert", self.methods(calls))
        self.assertNotIn("install", self.methods(calls))

    def test_waits_for_the_shared_confirmation(self):
        # The one prompt for all the proprietary extras is extras-confirm's job,
        # not this installer's. Opted in and the PDK runtime present, but not yet
        # confirmed, it neither prompts nor installs: it waits.
        self.prefs(enableLegacyClassic=True)
        r, calls = self.run_script()
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertNotIn("createAlert", self.methods(calls))
        self.assertIn("waiting for the shared download confirmation", r.stdout)
        self.assertEqual(self.installs(calls), [])

    def test_installs_then_nothing_to_do(self):
        self.prefs(enableLegacyClassic=True, classicDownloadConfirmed=True)
        r, calls = self.run_script()
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        inst = self.installs(calls)
        self.assertEqual(len(inst), 1)
        self.assertEqual(inst[0]["id"], "org.webosports.app.classic")
        self.assertEqual(inst[0]["seen"], sha(self.ipk))       # the checked file is the one handed over
        self.assertTrue(inst[0]["subscribe"])
        self.assertEqual(self.record(), {"id": "org.webosports.app.classic", "ipk": sha(self.ipk)})
        self.assertFalse(os.path.exists(inst[0]["ipkUrl"]))    # the download is not kept
        self.assertIn("launch", self.methods(calls))
        self.assertEqual(len(self.toasts(calls)), 1)
        self.assertIn("ready", self.toasts(calls)[0])
        self.assertEqual(self.state(), "done")
        self.assertFalse(os.path.exists(self.p("run/lock")))
        r, calls = self.run_script()
        self.assertIn("already installed", r.stdout)
        self.assertEqual(self.installs(calls), [])

    def test_waits_for_the_pdk_runtime(self):
        self.prefs(enableLegacyClassic=True, classicDownloadConfirmed=True, enableLegacyPdk=True)
        self.write_conf(CLASSIC_PDK_RUN=self.p("no-pdk-run"))
        r, calls = self.run_script()
        self.assertEqual(r.returncode, 0)
        self.assertIn("waiting for the PDK runtime", r.stdout)
        self.assertEqual(self.installs(calls), [])
        self.assertNotIn("createAlert", self.methods(calls))

    def test_pdk_not_chosen(self):
        self.prefs(enableLegacyClassic=True)
        self.write_conf(CLASSIC_PDK_RUN=self.p("no-pdk-run"))
        r, calls = self.run_script()
        self.assertEqual(r.returncode, 0)
        self.assertIn("has not chosen", r.stdout)
        self.assertNotIn("createAlert", self.methods(calls))

    def test_an_update_installs_without_asking(self):
        self.prefs(enableLegacyClassic=True, classicDownloadConfirmed=True)
        self.assertEqual(self.run_script()[0].returncode, 0)
        self.prefs(enableLegacyClassic=True)          # the confirmation is gone
        self.ipk = self.put("classic.ipk", b"classic 2, longer")
        self.write_conf()
        r, calls = self.run_script()
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertNotIn("createAlert", self.methods(calls))
        self.assertEqual(self.installs(calls)[0]["seen"], sha(self.ipk))
        self.assertEqual(self.record()["ipk"], sha(self.ipk))
        self.assertEqual(self.toasts(calls), ["Classic was updated."])

    def test_a_wrong_checksum_installs_nothing(self):
        self.prefs(enableLegacyClassic=True, classicDownloadConfirmed=True)
        self.write_conf(CLASSIC_SHA256="c" * 64)
        r, calls = self.run_script()
        self.assertEqual(r.returncode, 75)
        self.assertEqual(self.installs(calls), [])
        self.assertIn("Check your connection", self.toasts(calls)[0])
        self.assertFalse(os.path.exists(os.path.join(self.dir, "installed.json")))
        self.assertEqual(os.listdir(self.dir), [])
        self.assertEqual(self.state(), "failed")
        self.assertFalse(os.path.exists(self.p("run/lock")))

    def test_a_wrong_size_installs_nothing(self):
        self.prefs(enableLegacyClassic=True, classicDownloadConfirmed=True)
        for size in (len(self.ipk) - 1, len(self.ipk) + 1):
            self.write_conf(CLASSIC_SIZE=str(size))
            r, calls = self.run_script()
            self.assertEqual(r.returncode, 75)
            self.assertEqual(self.installs(calls), [])

    def test_a_dropped_download_is_tried_again(self):
        # Exit status 75 has the unit run it again. The rest of the retry
        # logic is pdk-install's, tested there.
        self.prefs(enableLegacyClassic=True, classicDownloadConfirmed=True)
        self.write_conf(CLASSIC_URL="file://" + self.p("gone.ipk"))
        for toasts in (1, 0):
            r, calls = self.run_script()
            self.assertEqual(r.returncode, 75, r.stdout + r.stderr)
            self.assertEqual(len(self.toasts(calls)), toasts)
        self.write_conf()
        self.assertEqual(self.run_script()[0].returncode, 0)
        self.assertFalse(os.path.exists(self.p("run/retry")))

    def test_appinstalld_fails(self):
        self.prefs(enableLegacyClassic=True, classicDownloadConfirmed=True)
        for how, said in (("failed", "install failed (-5)"), ("refused", "no such package")):
            r, calls = self.run_script(FAKE_INSTALL=how)
            self.assertEqual(r.returncode, 1, how)
            self.assertIn(said, r.stdout)
            self.assertEqual(self.toasts(calls), ["Classic could not be installed."])
            self.assertFalse(os.path.exists(os.path.join(self.dir, "installed.json")))
            self.assertEqual(self.state(), "failed")

    def test_appinstalld_never_answers(self):
        self.prefs(enableLegacyClassic=True, classicDownloadConfirmed=True)
        t0 = time.monotonic()
        r, _ = self.run_script(FAKE_INSTALL="silent", FAKE_TIMEOUT="1")
        self.assertLess(time.monotonic() - t0, 15)          # not the subscription's 30 s
        self.assertEqual(r.returncode, 1)
        self.assertIn("no answer from the installer", r.stdout)
        self.assertFalse(os.path.exists(os.path.join(self.dir, "installed.json")))

    def test_one_at_a_time(self):
        self.prefs(enableLegacyClassic=True, classicDownloadConfirmed=True)
        os.makedirs(self.p("run/lock"))
        r, calls = self.run_script()
        self.assertEqual(r.returncode, 0)
        self.assertIn("already running", r.stdout)
        self.assertEqual(self.installs(calls), [])

    def test_image_without_sources(self):
        self.prefs(enableLegacyClassic=True, classicDownloadConfirmed=True)
        self.write_conf(CLASSIC_URL="")
        r, calls = self.run_script()
        self.assertEqual(r.returncode, 0)
        self.assertIn("does not say where", r.stdout)
        self.assertEqual(self.installs(calls), [])

    def test_unticking_forgets_the_install(self):
        self.prefs(enableLegacyClassic=True, classicDownloadConfirmed=True)
        self.assertEqual(self.run_script()[0].returncode, 0)
        self.prefs(classicDownloadConfirmed=True)          # never asked: nothing is forgotten
        self.assertEqual(self.run_script(IFENABLED)[0].returncode, 0)
        self.assertTrue(os.path.exists(os.path.join(self.dir, "installed.json")))
        self.prefs(enableLegacyClassic=False, classicDownloadConfirmed=True)
        self.assertEqual(self.run_script(IFENABLED)[0].returncode, 0)
        self.assertFalse(os.path.exists(os.path.join(self.dir, "installed.json")))


if __name__ == "__main__":
    unittest.main(verbosity=1)
