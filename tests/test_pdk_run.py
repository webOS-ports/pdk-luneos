#!/usr/bin/env python3
"""Host tests for the launch-argument filter in tools/pdk-run.

sam passes a title its launch parameters as one JSON argument with its own
keys added; pdk-run drops those keys and passes nothing when nothing is left.
`pdk-run --launch-args <json>` prints what the title would get. Each case runs
under every POSIX shell found here (the device runs BusyBox sh).

    python3 -I tests/test_pdk_run.py
"""

import os
import shutil
import subprocess
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
PDK_RUN = os.path.join(HERE, "..", "tools", "pdk-run")

SHELLS = [s for s in (["dash"], ["bash", "--posix"], ["busybox", "sh"]) if shutil.which(s[0])]

SAM = ('"event":"launch","displayAffinity":0,"appId":"com.namconetworks.fc.en",'
       '"reason":"com.webos.lunasend-25374","nid":"com.namconetworks.fc.en",'
       '"@system_native_app":true')


def launch_args(shell, arg):
    r = subprocess.run(shell + [PDK_RUN, "--launch-args", arg],
                       capture_output=True, text=True, timeout=30, check=True)
    return r.stdout


class LaunchArgs(unittest.TestCase):
    def check(self, arg, want):
        self.assertTrue(SHELLS)
        for sh in SHELLS:
            with self.subTest(shell=sh[0]):
                self.assertEqual(launch_args(sh, arg), want)

    def test_sam_keys_only_gives_nothing(self):
        self.check("{" + SAM + "}", "")

    def test_spaced_sam_keys_give_nothing(self):
        self.check('{ "event" : "launch", "displayAffinity" : 0, "@system_native_app" : true }', "")

    def test_own_params_kept_after(self):
        self.check("{" + SAM + ',"target":"level3"}', '{"target":"level3"}\n')

    def test_own_params_kept_before(self):
        self.check('{"target":"level3",' + SAM + "}", '{"target":"level3"}\n')

    def test_own_params_kept_between(self):
        self.check('{"event":"launch","a":1,"nid":"x","b":{"c":[1,2]},"reason":"r"}',
                   '{"a":1,"b":{"c":[1,2]}}\n')

    def test_nested_keys_of_the_same_name_kept(self):
        self.check('{"event":"launch","x":{"event":"mine"}}', '{"x":{"event":"mine"}}\n')

    def test_nested_object_with_several_members_kept(self):
        self.check('{"x":{"a":1,"event":"mine"},"event":"launch"}', '{"x":{"a":1,"event":"mine"}}\n')

    def test_escaped_quote_and_comma_in_a_string_kept(self):
        self.check(r'{"a":"x\",","event":"launch"}', r'{"a":"x\","}' + "\n")

    def test_brackets_in_a_string_kept(self):
        self.check('{"a":"{[","event":"launch","b":"]}"}', '{"a":"{[","b":"]}"}\n')

    def test_key_named_in_a_value_kept(self):
        self.check('{"note":"event","event":"launch"}', '{"note":"event"}\n')

    def test_not_json_passed_as_is(self):
        self.check("-level", "-level\n")

    def test_empty_object_gives_nothing(self):
        self.check("{}", "")


class Launch(unittest.TestCase):
    """A whole launch, on the qemu path this host takes, with a qemu-arm that
    prints the arguments it would have given the title, then PDK_DEVICES."""

    APP = "app"

    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="pdkrun-", dir=os.path.join(HERE, ".."))
        self.app = os.path.join(self.tmp, self.APP)
        os.makedirs(os.path.join(self.tmp, "sysroot"))
        os.makedirs(self.app)
        open(os.path.join(self.app, "game"), "w").close()
        qemu = os.path.join(self.tmp, "qemu-arm")
        with open(qemu, "w") as f:
            f.write('#!/bin/sh\nfor a in "$@"; do printf "[%s]\\n" "$a"; done\n'
                    'printf "devices=%s\\n" "$PDK_DEVICES"\n')
        os.chmod(qemu, 0o755)

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def launch(self, shell, *args, devices=None):
        env = dict(os.environ, PDK_PREFIX=self.tmp)
        env.pop("PDK_DEVICES", None)
        if devices is not None:
            env["PDK_DEVICES"] = devices
        r = subprocess.run(shell + [PDK_RUN, self.app, "game", *args], env=env,
                           capture_output=True, text=True, timeout=30, check=True)
        return r.stdout.splitlines()

    def game_args(self, shell, *args):
        lines = self.launch(shell, *args)
        return lines[lines.index("[" + os.path.join(self.app, "game") + "]") + 1:-1]

    def devices(self):
        return {sh[0]: self.launch(sh)[-1] for sh in SHELLS}

    def check(self, args, want):
        self.assertTrue(SHELLS)
        for sh in SHELLS:
            with self.subTest(shell=sh[0]):
                self.assertEqual(self.game_args(sh, *args), want)

    def test_sam_launch_gives_no_argument(self):
        self.check(["{" + SAM + "}"], [])

    def test_own_params_reach_the_title(self):
        self.check(["{" + SAM + ',"target":"x y"}'], ['[{"target":"x y"}]'])

    def test_several_arguments_untouched(self):
        self.check(['{"event":"launch"}', "-v"], ['[{"event":"launch"}]', "[-v]"])


class PreTitle(Launch):
    """A title on the list of Pre titles without a metadata.json."""

    APP = "com.shortwaystudios.hypnotoad"

    def test_listed_title_is_a_pre_title(self):
        self.assertEqual(set(self.devices().values()), {"devices=101"})

    def test_metadata_wins(self):
        with open(os.path.join(self.app, "metadata.json"), "w") as f:
            f.write('{"version":1,"devices":[101, 701]}')
        self.assertEqual(set(self.devices().values()), {"devices=101,701"})


class SchoepsTitle(PreTitle):
    """Another on that list, whose touches missed on the panel."""

    APP = "com.thomasschoeps.app.superjump"


class TouchPadTitle(Launch):
    """A title on the list of TouchPad titles without a metadata.json."""

    APP = "com.kuuasema.supersonichd"

    def test_listed_title_is_a_touchpad_title(self):
        self.assertEqual(set(self.devices().values()), {"devices=701"})

    def test_metadata_wins(self):
        with open(os.path.join(self.app, "metadata.json"), "w") as f:
            f.write('{"version":1,"devices":[101]}')
        self.assertEqual(set(self.devices().values()), {"devices=101"})


class FieldrunnersTitle(TouchPadTitle):
    """Another on that list, the last one on its line."""

    APP = "com.subatomicstudios.fieldrunners"


class SparkleLiteTitle(PreTitle):
    """Another on that list, whose name begins with another's."""

    APP = "com.10tons.app.sparkle-lite"


class PianoTitle(PreTitle):
    """Another on that list, which opens no window on another screen."""

    APP = "com.godarderik.piano"


class RednecksTitle(PreTitle):
    """The last on that list."""

    APP = "com.remixmonkey.rva1"


class StardustTitle(PreTitle):
    """Now the last on that list, after a line break."""

    APP = "com.codeslaw.stardust"


class PixiTitle(Launch):
    """A title given the Pixi's screen, which has no device number."""

    APP = "de.draegerit.app.saberultimatepixi"

    def setUp(self):
        super().setUp()
        with open(os.path.join(self.tmp, "qemu-arm"), "a") as f:
            f.write('printf "art=%s\\n" "$PDK_ART_SCREEN"\n')

    def game_args(self, shell, *args):
        return super().game_args(shell, *args)[:-1]  # and the art= line

    def art(self, **kw):
        return {sh[0]: self.launch(sh, **kw)[-1] for sh in SHELLS}

    def test_listed_title_gets_the_pixi_screen(self):
        self.assertEqual(set(self.art().values()), {"art=320x400"})

    def test_devices_win(self):
        self.assertEqual(set(self.art(devices="101").values()), {"art="})

    def test_metadata_wins(self):
        with open(os.path.join(self.app, "metadata.json"), "w") as f:
            f.write('{"version":1,"devices":[101]}')
        self.assertEqual(set(self.art().values()), {"art="})


class PixiLookAlikeTitle(PixiTitle):
    """Not on that list, though its name begins with the listed one's."""

    APP = "de.draegerit.app.saberultimatepixi2"

    def test_listed_title_gets_the_pixi_screen(self):
        self.assertEqual(set(self.art().values()), {"art="})


class SaberUltimateTitle(PreTitle):
    """The Pre version, whose name begins the Pixi one's."""

    APP = "de.draegerit.app.saberultimate"


class SparkleHdTitle(Launch):
    """Sparkle HD, not on that list though its name begins like those on it."""

    APP = "com.10tons.sparklehd"

    def test_not_a_pre_title(self):
        self.assertEqual(set(self.devices().values()), {"devices="})


class OverstatedTitle(Launch):
    """A title whose metadata.json lists more screens than it draws for."""

    APP = "com.thing10.audioscape"

    def test_named_title_is_a_pre_title(self):
        self.assertEqual(set(self.devices().values()), {"devices=101"})

    def test_environment_wins(self):
        self.assertEqual({sh[0]: self.launch(sh, devices="701")[-1] for sh in SHELLS},
                         {sh[0]: "devices=701" for sh in SHELLS})

    def test_over_its_metadata(self):
        with open(os.path.join(self.app, "metadata.json"), "w") as f:
            f.write('{"version":1,"devices":[101,103,201,401,601,701]}')
        self.assertEqual(set(self.devices().values()), {"devices=101"})


class UnlistedTitle(Launch):
    APP = "com.shortwaystudios.hypnotoad2"

    def test_unlisted_title_gets_no_device(self):
        self.assertEqual(set(self.devices().values()), {"devices="})

    def test_metadata_read(self):
        with open(os.path.join(self.app, "metadata.json"), "w") as f:
            f.write('{"version":1,"devices":[101,103,201,401,601,701]}')
        self.assertEqual(set(self.devices().values()), {"devices=101,103,201,401,601,701"})


if __name__ == "__main__":
    unittest.main()
