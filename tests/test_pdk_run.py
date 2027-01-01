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

    def launch(self, shell, *args, devices=None, extra=None):
        env = dict(os.environ, PDK_PREFIX=self.tmp)
        env.pop("PDK_DEVICES", None)
        if devices is not None:
            env["PDK_DEVICES"] = devices
        env.update(extra or {})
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


class ScriptMain(Launch):
    """A title whose main is a start.sh that execs its binary (Worms)."""

    def write(self, name, data, mode=0o644):
        path = os.path.join(self.app, name)
        with open(path, "wb") as f:
            f.write(data)
        os.chmod(path, mode)

    def run_main(self, script, binary=b"\x7fELF\x01\x01\x01"):
        self.write("start.sh", script, 0o755)
        if binary is not None:
            self.write("Worms", binary)
        out = {}
        for sh in SHELLS:
            env = dict(os.environ, PDK_PREFIX=self.tmp)
            r = subprocess.run(sh + [PDK_RUN, self.app, "start.sh"], env=env,
                               capture_output=True, text=True, timeout=30, check=True)
            out[sh[0]] = r.stdout.splitlines()[-2]
        return set(out.values())

    def path(self, name):
        return {"[" + os.path.join(self.app, name) + "]"}

    def test_marmalade_start_sh_runs_its_binary(self):
        self.assertEqual(self.run_main(b'#!/bin/sh\n\ncd `dirname $0`\nexec "./Worms"\n'),
                         self.path("Worms"))

    def test_unquoted_with_script_arguments(self):
        self.assertEqual(self.run_main(b'#!/bin/sh\ncd "$(dirname "$0")"\nexec ./Worms "$@"\n'),
                         self.path("Worms"))

    def test_target_not_elf_keeps_the_script(self):
        self.assertEqual(self.run_main(b'#!/bin/sh\nexec "./Worms"\n', b"#!/bin/sh\n"),
                         self.path("start.sh"))

    def test_missing_target_keeps_the_script(self):
        self.assertEqual(self.run_main(b'#!/bin/sh\nexec "./Worms"\n', None),
                         self.path("start.sh"))

    def test_other_exec_arguments_keep_the_script(self):
        self.assertEqual(self.run_main(b'#!/bin/sh\nexec "./Worms" -x\n'),
                         self.path("start.sh"))

    def test_path_outside_the_app_keeps_the_script(self):
        self.assertEqual(self.run_main(b'#!/bin/sh\nexec "./../Worms"\n'),
                         self.path("start.sh"))

    def test_elf_main_untouched(self):
        self.write("game", b"\x7fELF\x01\x01\x01")
        self.assertEqual({self.launch(sh)[-2] for sh in SHELLS}, self.path("game"))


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


class MakeASceneTitle(TouchPadTitle):
    """Another on that list, the first of its line's three."""

    APP = "com.innivo.makeascene.farm"


class MakeASceneJungleTitle(TouchPadTitle):
    """Another on that list, one of a family whose names share a beginning."""

    APP = "com.innivo.makeascene.jungle"


class MakeAScenePolarTitle(TouchPadTitle):
    """The last on that list."""

    APP = "com.innivo.makeascene.polaradventure"


class MakeASceneOtherTitle(Launch):
    """Not on that list, though its name begins as theirs do."""

    APP = "com.innivo.makeascene"

    def test_unlisted_title_has_no_devices(self):
        self.assertEqual(set(self.devices().values()), {"devices="})


class KOReaderTitle(Launch):
    """A title that brings a libstdc++ of its own: libcxxarmel goes first."""

    APP = "com.magq.koreader"

    def setUp(self):
        super().setUp()
        os.makedirs(os.path.join(self.tmp, "sysroot", "usr", "lib"))
        self.lib = os.path.join(self.tmp, "sysroot", "usr", "lib", "libcxxarmel.so")
        open(self.lib, "w").close()

    def preload(self, sh):
        return [a for a in self.launch(sh) if a.startswith("[LD_PRELOAD=")]

    def test_preloaded(self):
        for sh in SHELLS:
            with self.subTest(shell=sh[0]):
                self.assertEqual(self.preload(sh), ["[LD_PRELOAD=" + self.lib + "]"])

    def test_ahead_of_pdk_env(self):
        with open(os.path.join(self.app, "pdk.env"), "w") as f:
            f.write("PDK_PRELOAD=/x/own.so\n")
        for sh in SHELLS:
            with self.subTest(shell=sh[0]):
                self.assertEqual(self.preload(sh), ["[LD_PRELOAD=" + self.lib + ":/x/own.so]"])

    def test_not_without_the_library(self):
        os.remove(self.lib)
        for sh in SHELLS:
            with self.subTest(shell=sh[0]):
                self.assertEqual(self.preload(sh), [])


class KOReaderOtherTitle(KOReaderTitle):
    """Not that title, though its name begins as its does."""

    APP = "com.magq.koreader2"

    def test_preloaded(self):
        for sh in SHELLS:
            with self.subTest(shell=sh[0]):
                self.assertEqual(self.preload(sh), [])

    def test_ahead_of_pdk_env(self):
        with open(os.path.join(self.app, "pdk.env"), "w") as f:
            f.write("PDK_PRELOAD=/x/own.so\n")
        for sh in SHELLS:
            with self.subTest(shell=sh[0]):
                self.assertEqual(self.preload(sh), ["[LD_PRELOAD=/x/own.so]"])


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


class HardwareIdTitle(Launch):
    """Orcrest, which picks its screen by PDL_GetHardwareID."""

    APP = "com.badillo.rivera.app.orcrest"

    def setUp(self):
        super().setUp()
        with open(os.path.join(self.tmp, "qemu-arm"), "a") as f:
            f.write('printf "hw=%s\\n" "$PDL_HARDWARE_ID"\n')

    def game_args(self, shell, *args):
        return super().game_args(shell, *args)[:-1]  # and the hw= line

    def hw(self, env=None):
        out = {}
        for sh in SHELLS:
            old = os.environ.pop("PDL_HARDWARE_ID", None)
            try:
                if env is not None:
                    os.environ["PDL_HARDWARE_ID"] = env
                out[sh[0]] = self.launch(sh)[-1]
            finally:
                os.environ.pop("PDL_HARDWARE_ID", None)
                if old is not None:
                    os.environ["PDL_HARDWARE_ID"] = old
        return out

    def test_named_title_is_told_it_is_on_a_pre(self):
        self.assertTrue(SHELLS)
        self.assertEqual(set(self.hw().values()), {"hw=101"})

    def test_environment_wins(self):
        self.assertEqual(set(self.hw("501").values()), {"hw=501"})

    def test_pdk_env_wins(self):
        with open(os.path.join(self.app, "pdk.env"), "w") as f:
            f.write("PDL_HARDWARE_ID=601\n")
        self.assertEqual(set(self.hw().values()), {"hw=601"})

    def test_devices_untouched(self):
        self.assertEqual({self.launch(sh)[-2] for sh in SHELLS}, {"devices="})


class HardwareIdLookAlikeTitle(HardwareIdTitle):
    """Not named, though its name begins with Orcrest's."""

    APP = "com.badillo.rivera.app.orcrest2"

    def test_named_title_is_told_it_is_on_a_pre(self):
        self.assertEqual(set(self.hw().values()), {"hw="})

    def test_devices_untouched(self):
        pass


class EnvLaunch(Launch):
    """A launch whose qemu-arm also prints the variables in SHOW."""

    SHOW = ()

    def setUp(self):
        super().setUp()
        with open(os.path.join(self.tmp, "qemu-arm"), "a") as f:
            for v in self.SHOW:
                f.write('printf "%s=%%s\\n" "$%s"\n' % (v, v))

    def game_args(self, shell, *args):
        return super().game_args(shell, *args)[:len(super().game_args(shell, *args)) - len(self.SHOW)]

    def shown(self, shell, *args, **kw):
        lines = self.launch(shell, *args, **kw)
        return dict(l.split("=", 1) for l in lines[-len(self.SHOW):])


class HybridPlugin(EnvLaunch):
    """A hybrid app's plugin, started by pdk-hybridd with PDL_HYBRID_FD."""

    APP = "com.example.hybrid"
    SHOW = ("SDL_VIDEODRIVER",)

    def args(self, shell, *args, **kw):
        lines = self.launch(shell, *args, **kw)
        return lines[lines.index("[" + os.path.join(self.app, "game") + "]") + 1:-1 - len(self.SHOW)]

    def test_one_param_is_the_plugins_own(self):
        # what would be SAM's launch JSON is passed as it is
        self.assertTrue(SHELLS)
        one = "{" + SAM + "}"
        for sh in SHELLS:
            with self.subTest(shell=sh[0]):
                self.assertEqual(self.args(sh, one, extra={"PDL_HYBRID_FD": "7"}), ["[" + one + "]"])
                self.assertEqual(self.args(sh, one), [])

    def test_no_window_of_its_own(self):
        for sh in SHELLS:
            with self.subTest(shell=sh[0]):
                self.assertEqual(self.shown(sh, extra={"PDL_HYBRID_FD": "7"})["SDL_VIDEODRIVER"], "dummy")
                self.assertEqual(self.shown(sh)["SDL_VIDEODRIVER"], "wayland")
                self.assertEqual(self.shown(sh, extra={"PDL_HYBRID_FD": "7", "SDL_VIDEODRIVER": "x11"})
                                 ["SDL_VIDEODRIVER"], "x11")


class SysvShmTitle(EnvLaunch):
    """Advanced Chess, whose plugin needs System V shared memory."""

    APP = "com.vocshopgames.chess"
    SHOW = ("PDK_SYSV_SHM",)
    WANT = "1"

    def test_named_title_gets_shared_memory(self):
        self.assertTrue(SHELLS)
        for sh in SHELLS:
            with self.subTest(shell=sh[0]):
                self.assertEqual(self.shown(sh, extra={"PDK_SYSV_SHM": ""})["PDK_SYSV_SHM"], self.WANT)
                self.assertEqual(self.shown(sh, extra={"PDK_SYSV_SHM": "0"})["PDK_SYSV_SHM"], "0")

    def test_segments_nobody_maps_are_removed(self):
        import mmap
        tag = "%d-%d" % (os.getpid(), id(self))
        unmapped = "/dev/shm/pdk-sysv-9%s" % tag.replace("-", "")
        mapped = unmapped + "1"
        other = "/dev/shm/pdk-sysvx-" + tag
        for path in (unmapped, mapped, other):
            with open(path, "wb") as f:
                f.write(b"\0" * 4096)
        f = open(mapped, "r+b")
        m = mmap.mmap(f.fileno(), 4096)
        try:
            self.launch(SHELLS[0])
            self.assertFalse(os.path.exists(unmapped))
            self.assertTrue(os.path.exists(mapped))
            self.assertTrue(os.path.exists(other))
        finally:
            m.close()
            f.close()
            for path in (unmapped, mapped, other):
                if os.path.exists(path):
                    os.remove(path)


class SysvShmLookAlikeTitle(SysvShmTitle):
    """Not named, though its name begins with Advanced Chess's."""

    APP = "com.vocshopgames.chess2"
    WANT = ""


class UnlistedTitle(Launch):
    APP = "com.shortwaystudios.hypnotoad2"

    def test_unlisted_title_gets_no_device(self):
        self.assertEqual(set(self.devices().values()), {"devices="})

    def test_metadata_read(self):
        with open(os.path.join(self.app, "metadata.json"), "w") as f:
            f.write('{"version":1,"devices":[101,103,201,401,601,701]}')
        self.assertEqual(set(self.devices().values()), {"devices=101,103,201,401,601,701"})


class ApkenvTitle(Launch):
    """An Android game packaged with apkenv: its main binary is apkenv, the
    game is under android/."""

    APP = "com.apkenv.tinydeathstar"
    BIN = "apkenv"
    ANDROID = True

    def setUp(self):
        super().setUp()
        open(os.path.join(self.app, self.BIN), "w").close()
        if self.ANDROID:
            os.makedirs(os.path.join(self.app, "android"))
        with open(os.path.join(self.tmp, "qemu-arm"), "a") as f:
            f.write('printf "mono=%s\\n" "$MONO_DISABLE_SHM"\n'
                    'printf "egl=%s\\n" "$SDL_VIDEO_EGL_DRIVER"\n')

    def launch(self, shell, *args, devices=None):
        lines = self.lines(shell, devices=devices, args=args)
        return lines[:-2]                   # and the mono= and egl= lines

    def game_args(self, shell, *args):
        lines = self.launch(shell, *args)
        return lines[lines.index("[" + os.path.join(self.app, self.BIN) + "]") + 1:-1]

    def lines(self, shell, devices=None, env=None, args=()):
        e = dict(os.environ, PDK_PREFIX=self.tmp)
        for k in ("PDK_DEVICES", "MONO_DISABLE_SHM", "SDL_VIDEO_EGL_DRIVER"):
            e.pop(k, None)
        if devices is not None:
            e["PDK_DEVICES"] = devices
        e.update(env or {})
        r = subprocess.run(shell + [PDK_RUN, self.app, self.BIN, *args], env=e,
                           capture_output=True, text=True, timeout=30, check=True)
        return r.stdout.splitlines()

    def value(self, key, **kw):
        out = {}
        for sh in SHELLS:
            lines = self.lines(sh, **kw)
            out[sh[0]] = [ln for ln in lines if ln.startswith(key)]
        return out

    def same(self, key, want, **kw):
        self.assertTrue(SHELLS)
        self.assertEqual(self.value(key, **kw), {sh[0]: [want] for sh in SHELLS})

    def test_touchpad_screen(self):
        self.same("devices=", "devices=701")

    def test_devices_win(self):
        self.same("devices=", "devices=101", devices="101")

    def test_mono_without_shared_memory(self):
        self.same("mono=", "mono=1")

    def test_mono_setting_wins(self):
        self.same("mono=", "mono=0", env={"MONO_DISABLE_SHM": "0"})

    def test_gl_forwarders_come_first(self):
        self.same("[LD_LIBRARY_PATH=", "[LD_LIBRARY_PATH=/usr/lib/glfwd:/lib:/usr/lib:%s:%s/.]"
                  % (self.app, self.app))

    def test_no_egl_driver_without_the_library(self):
        self.same("egl=", "egl=")

    def test_egl_driver_where_installed(self):
        d = os.path.join(self.tmp, "sysroot", "usr", "lib", "glfwd")
        os.makedirs(d)
        open(os.path.join(d, "libEGL_title.so"), "w").close()
        self.same("egl=", "egl=" + os.path.join(d, "libEGL_title.so"))

    def test_egl_setting_wins(self):
        d = os.path.join(self.tmp, "sysroot", "usr", "lib", "glfwd")
        os.makedirs(d)
        open(os.path.join(d, "libEGL_title.so"), "w").close()
        self.same("egl=", "egl=libEGL.so.1", env={"SDL_VIDEO_EGL_DRIVER": "libEGL.so.1"})


class NotApkenvTitle(ApkenvTitle):
    """A binary named apkenv with no game under android/: none of it."""

    ANDROID = False

    def test_touchpad_screen(self):
        self.same("devices=", "devices=")

    def test_mono_without_shared_memory(self):
        self.same("mono=", "mono=")

    def test_mono_setting_wins(self):
        self.same("mono=", "mono=0", env={"MONO_DISABLE_SHM": "0"})

    def test_gl_forwarders_come_first(self):
        self.same("[LD_LIBRARY_PATH=", "[LD_LIBRARY_PATH=/lib:/usr/lib:%s:%s/.]" % (self.app, self.app))

    def test_egl_driver_where_installed(self):
        d = os.path.join(self.tmp, "sysroot", "usr", "lib", "glfwd")
        os.makedirs(d)
        open(os.path.join(d, "libEGL_title.so"), "w").close()
        self.same("egl=", "egl=")


class AndroidFolderTitle(NotApkenvTitle):
    """A game under android/ run by a binary of another name: none of it."""

    APP = "com.example.androidfolder"
    BIN = "game2"
    ANDROID = True


class NativeBase(unittest.TestCase):
    """A launch on the native path (uname says aarch64), through a loader that
    prints its arguments and what libselfexe is told."""

    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="pdkrun-", dir=os.path.join(HERE, ".."))
        self.app = os.path.join(self.tmp, "app")
        self.lib = os.path.join(self.tmp, "sysroot", "usr", "lib")
        os.makedirs(self.lib)
        os.makedirs(os.path.join(self.tmp, "sysroot", "lib"))
        os.makedirs(self.app)
        open(os.path.join(self.app, "game"), "w").close()      # no executable bit
        self.loader = os.path.join(self.tmp, "sysroot", "lib", "ld-linux.so.3")
        with open(self.loader, "w") as f:
            f.write('#!/bin/sh\n[ "$1" = --version ] && exit 0\n'
                    'for a in "$@"; do printf "[%s]\\n" "$a"; done\n'
                    'printf "LD_PRELOAD=%s\\nPDK_SELF_EXE=%s\\nPDK_SELF_LOADER=%s\\n" '
                    '"$LD_PRELOAD" "$PDK_SELF_EXE" "$PDK_SELF_LOADER"\n')
        os.chmod(self.loader, 0o755)
        self.bin = os.path.join(self.tmp, "bin")
        os.makedirs(self.bin)
        with open(os.path.join(self.bin, "uname"), "w") as f:
            f.write("#!/bin/sh\necho aarch64\n")
        os.chmod(os.path.join(self.bin, "uname"), 0o755)
        self.selfexe = os.path.join(self.lib, "libselfexe.so")
        open(self.selfexe, "w").close()

    def tearDown(self):
        shutil.rmtree(self.tmp)

    def shown(self, shell, extra=None):
        env = dict(os.environ, PDK_PREFIX=self.tmp, PATH=self.bin + ":" + os.environ["PATH"])
        for v in ("PDK_QEMU", "PDK_SELFEXE", "PDK_PRELOAD", "LD_PRELOAD", "PDK_SELF_EXE", "PDK_SELF_LOADER"):
            env.pop(v, None)
        env.update(extra or {})
        r = subprocess.run(shell + [PDK_RUN, self.app, "game"], env=env,
                           capture_output=True, text=True, timeout=30, check=True)
        lines = r.stdout.splitlines()
        self.assertIn("[" + os.path.join(self.app, "game") + "]", lines)
        return dict(l.split("=", 1) for l in lines if "=" in l and not l.startswith("["))

    # BusyBox sh runs its own uname applet, not the one on PATH.
    NATIVE_SHELLS = [sh for sh in SHELLS if sh[0] != "busybox"]

    def each(self, want, extra=None):
        self.assertTrue(self.NATIVE_SHELLS)
        for sh in self.NATIVE_SHELLS:
            with self.subTest(shell=sh[0]):
                self.assertEqual(self.shown(sh, extra), want)


class NativeLaunch(NativeBase):
    def test_through_the_loader_the_title_is_named(self):
        self.each({"LD_PRELOAD": self.selfexe,
                   "PDK_SELF_EXE": os.path.join(self.app, "game"),
                   "PDK_SELF_LOADER": self.loader})

    def test_ahead_of_the_other_preloads(self):
        titlefix = os.path.join(self.lib, "libtitlefix.so")
        open(titlefix, "w").close()
        with open(os.path.join(self.app, "pdk.env"), "w") as f:
            f.write("PDK_PRELOAD=/x/own.so\n")
        self.each({"LD_PRELOAD": self.selfexe + ":" + titlefix + ":/x/own.so",
                   "PDK_SELF_EXE": os.path.join(self.app, "game"),
                   "PDK_SELF_LOADER": self.loader})

    def test_not_without_the_library(self):
        os.remove(self.selfexe)
        self.each({"LD_PRELOAD": "", "PDK_SELF_EXE": "", "PDK_SELF_LOADER": ""})

    def test_not_when_turned_off(self):
        self.each({"LD_PRELOAD": "", "PDK_SELF_EXE": "", "PDK_SELF_LOADER": ""},
                  extra={"PDK_SELFEXE": "0"})


class HwglHelper(NativeBase):
    """PDK_HWGL=1 on the native path: where pdk-run finds pdk-hwgl."""

    def setUp(self):
        super().setUp()
        os.makedirs(os.path.join(self.lib, "hwgl"))
        self.libexec = os.path.join(self.tmp, "libexec")
        os.makedirs(self.libexec)
        with open(self.loader, "a") as f:
            f.write('printf "PDK_HWGL_HELPER=%s\\nLD_LIBRARY_PATH=%s\\n" '
                    '"$PDK_HWGL_HELPER" "$LD_LIBRARY_PATH"\n')

    def helper(self, where, mode=0o755):
        path = os.path.join(where, "pdk-hwgl")
        open(path, "w").close()
        os.chmod(path, mode)
        return path

    def found(self, extra=None):
        """The helper pdk-run gives the title, and whether hwgl's libraries
        come first, the same in each shell."""
        env = {"PDK_HWGL": "1", "PDK_LIBEXEC": self.libexec, "PDK_HWGL_HELPER": ""}
        env.update(extra or {})
        out = set()
        self.assertTrue(self.NATIVE_SHELLS)
        for sh in self.NATIVE_SHELLS:
            v = self.shown(sh, env)
            out.add((v["PDK_HWGL_HELPER"],
                     v["LD_LIBRARY_PATH"].startswith(os.path.join(self.lib, "hwgl") + ":")))
        self.assertEqual(len(out), 1, out)
        return out.pop()

    def test_the_images_helper(self):
        h = self.helper(self.libexec)
        self.assertEqual(self.found(), (h, True))

    def test_one_beside_pdk_run_first(self):
        self.helper(self.libexec)
        h = self.helper(self.tmp)
        self.assertEqual(self.found(), (h, True))

    def test_named_one_first(self):
        self.helper(self.tmp)
        self.helper(self.libexec)
        other = os.path.join(self.tmp, "other")
        os.makedirs(other)
        h = self.helper(other)
        self.assertEqual(self.found({"PDK_HWGL_HELPER": h}), (h, True))

    def test_named_one_missing_turns_it_off(self):
        self.helper(self.libexec)
        none = os.path.join(self.tmp, "none")
        self.assertEqual(self.found({"PDK_HWGL_HELPER": none}), (none, False))

    def test_none_turns_it_off(self):
        self.assertEqual(self.found(), ("", False))

    def test_not_executable_is_none(self):
        self.helper(self.libexec, 0o644)
        self.assertEqual(self.found(), ("", False))

    def test_not_executable_beside_pdk_run_passed_over(self):
        self.helper(self.tmp, 0o644)
        h = self.helper(self.libexec)
        self.assertEqual(self.found(), (h, True))

    def test_off_unless_asked(self):
        self.helper(self.libexec)
        self.assertEqual(self.found({"PDK_HWGL": ""}), ("", False))


class ScreenSize(Launch):
    """The panel's mode, from DRM or else from the framebuffer."""

    def setUp(self):
        super().setUp()
        with open(os.path.join(self.tmp, "qemu-arm"), "a") as f:
            f.write('printf "screen=%s\\n" "${PDK_SCREEN_WIDTH}x$PDK_SCREEN_HEIGHT"\n')

    def game_args(self, shell, *args):
        return super().game_args(shell, *args)[:-1]  # and the screen= line

    def sysfs(self, name, data):
        path = os.path.join(self.tmp, "sys", "class", name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "w") as f:
            f.write(data)

    def check_screen(self, want, **extra):
        env = {"PDK_SYSFS": os.path.join(self.tmp, "sys"), "PDK_SCREEN_WIDTH": "", "PDK_SCREEN_HEIGHT": ""}
        env.update(extra)
        for sh in SHELLS:
            with self.subTest(shell=sh[0]):
                self.assertEqual(self.launch(sh, extra=env)[-1], "screen=" + want)

    def test_neither(self):
        self.check_screen("1024x768")

    def test_framebuffer(self):
        self.sysfs("graphics/fb0/modes", "U:1536x2048p-0\n")
        self.check_screen("1536x2048")

    def test_drm_wins(self):
        self.sysfs("graphics/fb0/modes", "U:1536x2048p-0\n")
        self.sysfs("drm/card0-DSI-1/status", "connected\n")
        self.sysfs("drm/card0-DSI-1/modes", "800x1280\n")
        self.check_screen("800x1280")

    def test_app_setting_wins(self):
        self.sysfs("graphics/fb0/modes", "U:1536x2048p-0\n")
        self.check_screen("320x480", PDK_SCREEN_WIDTH="320", PDK_SCREEN_HEIGHT="480")

    def test_useless_modes_passed_over(self):
        for mode in ("", "\n", "U:0x0p-0\n", "U:x\n", "none\n", "U:1536\n"):
            with self.subTest(mode=mode):
                self.sysfs("graphics/fb0/modes", mode)
                self.check_screen("1024x768")


if __name__ == "__main__":
    unittest.main()
