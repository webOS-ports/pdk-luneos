#!/usr/bin/env python3
"""Host tests for tools/pdk-sysroot-assemble. Builds small .debs and tarballs
on the fly; needs no network.

    python3 -I tests/test_assemble.py
"""

import contextlib
import hashlib
import importlib.machinery
import importlib.util
import io
import os
import shutil
import tarfile
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
TOOL = os.path.join(HERE, "..", "tools", "pdk-sysroot-assemble")
_loader = importlib.machinery.SourceFileLoader("assemble", TOOL)
_spec = importlib.util.spec_from_loader("assemble", _loader)
A = importlib.util.module_from_spec(_spec)
_loader.exec_module(A)


def tar_bytes(entries, mode="w:xz"):
    """entries: (name, bytes) for a file, (name, None) for a directory,
    (name, "->target") for a symlink."""
    buf = io.BytesIO()
    with tarfile.open(fileobj=buf, mode=mode) as tf:
        for name, data in entries:
            ti = tarfile.TarInfo(name)
            if data is None:
                ti.type, ti.mode = tarfile.DIRTYPE, 0o755
                tf.addfile(ti)
            elif isinstance(data, str) and data.startswith("->"):
                ti.type, ti.linkname = tarfile.SYMTYPE, data[2:]
                tf.addfile(ti)
            else:
                ti.size, ti.mode = len(data), 0o644
                tf.addfile(ti, io.BytesIO(data))
    return buf.getvalue()


def ar_bytes(members):
    out = [b"!<arch>\n"]
    for name, data in members:
        hdr = f"{name + '/':<16}{0:<12}{0:<6}{0:<6}{100644:<8}{len(data):<10}`\n".encode()
        assert len(hdr) == 60
        out += [hdr, data, b"\n" if len(data) & 1 else b""]
    return b"".join(out)


def deb_bytes(entries, data_name="data.tar.xz"):
    mode = {"data.tar.xz": "w:xz", "data.tar.gz": "w:gz", "data.tar": "w"}[data_name]
    # an odd-sized control member, so the reader has to skip ar's padding byte
    return ar_bytes([("debian-binary", b"2.0\n"), ("control.tar.xz", b"x" * 7),
                     (data_name, tar_bytes(entries, mode))])


def sha(b):
    return hashlib.sha256(b).hexdigest()


class Quiet(A.Progress):
    def __init__(self, total=1):
        super().__init__(total, out=io.StringIO())
        self.reports = []

    def report(self, pct, what):
        self.reports.append(pct)


class TmpCase(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="pdk-assemble-test.")
        self.addCleanup(shutil.rmtree, self.tmp)

    def path(self, *p):
        return os.path.join(self.tmp, *p)

    def write(self, rel, data):
        p = self.path(rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "wb") as f:
            f.write(data)
        return p


class TestLock(TmpCase):
    def test_reads_entries_and_snapshot(self):
        p = self.write("lock", ("# c\nsnapshot 20260711T101637Z\n"
                                f"libc6 2.36 10 {'a' * 64} pool/main/g/glibc/libc6.deb\n").encode())
        stamp, e = A.read_lock(p)
        self.assertEqual(stamp, "20260711T101637Z")
        self.assertEqual(e, [("libc6", "2.36", 10, "a" * 64, "pool/main/g/glibc/libc6.deb")])

    def test_refusals(self):
        for bad in (f"libc6 2.36 10 {'a' * 64}\n",                      # 4 fields
                    f"libc6 2.36 1x {'a' * 64} pool/x.deb\n",            # size
                    f"libc6 2.36 10 {'A' * 64} pool/x.deb\n",            # upper case
                    f"libc6 2.36 10 {'a' * 63} pool/x.deb\n",            # short
                    f"libc6 2.36 10 {'a' * 64} /etc/passwd\n",           # absolute
                    f"libc6 2.36 10 {'a' * 64} pool/../../x.deb\n",      # escape
                    "snapshot 1\n"):                                    # no packages
            with self.subTest(bad=bad):
                with self.assertRaises(A.Failure):
                    A.read_lock(self.write("lock", bad.encode()))


class TestDeb(TmpCase):
    def test_finds_data_after_padding(self):
        for name in ("data.tar.xz", "data.tar.gz", "data.tar"):
            with self.subTest(name=name):
                deb = self.write("p.deb", deb_bytes([("./usr/lib/x.so", b"x")], name))
                root = self.path("root-" + name)
                os.makedirs(root)
                A.unpack_deb(deb, root)
                with open(os.path.join(root, "usr/lib/x.so"), "rb") as f:
                    self.assertEqual(f.read(), b"x")

    def test_refusals(self):
        root = self.path("root")
        os.makedirs(root)
        for data, why in ((b"not an ar", "magic"),
                          (ar_bytes([("debian-binary", b"2.0\n")]), "no data member"),
                          (ar_bytes([("data.tar.zst", b"xx")]), "compression"),
                          (b"!<arch>\n" + b"x" * 60, "header")):
            with self.subTest(why=why):
                with self.assertRaises(A.Failure):
                    A.unpack_deb(self.write("bad.deb", data), root)


class TestExtract(TmpCase):
    def test_replaces_a_symlink_instead_of_writing_through_it(self):
        root = self.path("root")
        lib = os.path.join(root, "usr/lib")
        os.makedirs(lib)
        with open(os.path.join(lib, "libGLESv1_CM.so.1"), "wb") as f:
            f.write(b"mesa")
        os.symlink("libGLESv1_CM.so.1", os.path.join(lib, "libGLES_CM.so"))
        A.unpack_tar(self.write("t.tar.xz", tar_bytes([("usr/lib/libGLES_CM.so", b"shim")])), root)
        self.assertFalse(os.path.islink(os.path.join(lib, "libGLES_CM.so")))
        with open(os.path.join(lib, "libGLESv1_CM.so.1"), "rb") as f:
            self.assertEqual(f.read(), b"mesa")
        with open(os.path.join(lib, "libGLES_CM.so"), "rb") as f:
            self.assertEqual(f.read(), b"shim")

    def test_a_symlink_replaces_a_file_and_a_directory_stays(self):
        root = self.path("root")
        os.makedirs(os.path.join(root, "d"))
        self.write("root/f", b"old")
        A.unpack_tar(self.write("t.tar.xz", tar_bytes([("f", "->g"), ("d", None), ("./d/x", b"1")])), root)
        self.assertEqual(os.readlink(os.path.join(root, "f")), "g")
        self.assertTrue(os.path.isdir(os.path.join(root, "d")))

    def test_refuses_escapes(self):
        outside = self.path("outside")
        os.makedirs(outside)
        root = self.path("root")
        os.makedirs(root)
        os.symlink(outside, os.path.join(root, "esc"))
        for entries in ([("../evil", b"x")], [("esc/evil", b"x")], [("a/../../evil", b"x")]):
            with self.subTest(entries=entries):
                with self.assertRaises(A.Failure):
                    A.unpack_tar(self.write("t.tar.xz", tar_bytes(entries)), root)
        self.assertEqual(os.listdir(outside), [])
        self.assertFalse(os.path.exists(self.path("evil")))

    def test_a_link_to_a_directory_stays_for_a_directory_entry(self):
        root = self.path("root")
        os.makedirs(os.path.join(root, "lib"))
        os.symlink("lib", os.path.join(root, "lib64"))
        A.unpack_tar(self.write("t.tar.xz", tar_bytes([("lib64", None), ("lib64/x", b"1")])), root)
        self.assertTrue(os.path.islink(os.path.join(root, "lib64")))
        self.assertTrue(os.path.isfile(os.path.join(root, "lib/x")))

    def test_absolute_names_land_inside(self):
        root = self.path("root")
        os.makedirs(root)
        A.unpack_tar(self.write("t.tar.xz", tar_bytes([("/etc/x", b"1")])), root)
        self.assertTrue(os.path.isfile(os.path.join(root, "etc/x")))


class TestFetch(TmpCase):
    def test_checks_and_falls_back(self):
        good = self.write("good", b"payload")
        bad = self.write("bad", b"payloaX")
        dest = self.path("cache", "f")
        os.makedirs(self.path("cache"))
        p = Quiet(100)
        A.fetch([bad, good], dest, 7, sha(b"payload"), p, "f")
        with open(dest, "rb") as f:
            self.assertEqual(f.read(), b"payload")
        self.assertEqual(p.done, 7)      # the bad source's bytes were taken back
        self.assertFalse(os.path.exists(dest + ".part"))

    def test_all_sources_bad(self):
        os.makedirs(self.path("cache"))
        dest = self.path("cache", "f")
        with self.assertRaises(A.Failure) as cm:
            A.fetch([self.write("a", b"abc"), self.path("missing")], dest, None, sha(b"xyz"), Quiet(), "f")
        self.assertIn("checksum", str(cm.exception))
        self.assertFalse(os.path.exists(dest))

    def test_size_is_checked_even_when_the_checksum_would_match(self):
        os.makedirs(self.path("cache"))
        src = self.write("a", b"abc")
        with self.assertRaises(A.Failure):
            A.fetch([src], self.path("cache", "f"), 4, sha(b"abc"), Quiet(), "f")

    def test_url_source_stops_past_the_pinned_size(self):
        os.makedirs(self.path("cache"))
        src = "file://" + self.write("big", b"x" * 200000)
        with self.assertRaises(A.Failure) as cm:
            A.fetch([src], self.path("cache", "f"), 10, sha(b"x" * 10), Quiet(), "f")
        self.assertIn("larger than pinned", str(cm.exception))

    def test_reuses_a_good_cached_file(self):
        os.makedirs(self.path("cache"))
        dest = self.write("cache/f", b"payload")
        A.fetch([self.path("missing")], dest, 7, sha(b"payload"), Quiet(), "f")
        self.assertTrue(os.path.exists(dest))

    def test_replaces_a_bad_cached_file(self):
        dest = self.write("cache/f", b"stale")
        A.fetch(["file://" + self.write("good", b"payload")], dest, 7, sha(b"payload"), Quiet(), "f")
        with open(dest, "rb") as f:
            self.assertEqual(f.read(), b"payload")


class TestTree(TmpCase):
    def make_root(self):
        r = self.path("root")
        ma = os.path.join(r, "usr/lib", A.MA)
        os.makedirs(ma)
        os.makedirs(os.path.join(r, "lib", A.MA))
        # where Debian's libsdl1.2-compat puts it
        self.write(f"root/usr/lib/{A.MA}/sdl12-compat/libSDL-1.2.so.1.2.60", b"compat")
        os.symlink("libSDL-1.2.so.1.2.60", os.path.join(ma, "sdl12-compat/libSDL-1.2.so.0"))
        os.symlink("sdl12-compat/libSDL-1.2.so.0", os.path.join(ma, "libSDL-1.2.so.0"))
        self.write(f"root/usr/lib/{A.MA}/libexpat.so.1.8.10", b"expat")
        self.write(f"root/lib/{A.MA}/libdl.so.2", b"dl")
        self.write(f"root/lib/{A.MA}/libz.so.1", b"z")
        self.write(f"root/usr/lib/{A.MA}/dri/x_dri.so", b"dri")
        os.link(os.path.join(ma, "dri/x_dri.so"), os.path.join(ma, "dri/y_dri.so"))
        self.write("root/usr/lib/libpng12.so.0", b"png")
        self.write("root/usr/lib/libamrnbcodec.so", b"amr")
        return r

    def test_flatten_and_links(self):
        r = self.make_root()
        A.flatten(r)
        lib = os.path.join(r, "usr/lib")
        self.assertEqual(os.readlink(os.path.join(lib, "libSDL-1.2.so.0")), "sdl12-compat/libSDL-1.2.so.0")
        self.assertTrue(os.path.isfile(os.path.join(lib, "dri/x_dri.so")))
        self.assertTrue(os.path.isfile(os.path.join(lib, A.MA, "dri/x_dri.so")))   # kept
        # hard links stay hard links: one inode for the two copied names
        x, y = (os.stat(os.path.join(lib, "dri", n)) for n in ("x_dri.so", "y_dri.so"))
        self.assertEqual(x.st_ino, y.st_ino)
        A.finish_tree(r, lambda m: None)

        def rl(n):
            return os.readlink(os.path.join(lib, n))
        self.assertEqual(rl("libGLES_CM.so"), "libGLESv1_CM.so.1")
        self.assertEqual(rl("libEGL.so"), "libEGL.so.1")
        self.assertEqual(rl("libpng.so.3"), "libpng12.so.0")
        self.assertEqual(rl("libexpat.so.0"), "libexpat.so.1.8.10")
        self.assertEqual(rl("libz.so.1"), "../../lib/libz.so.1")
        self.assertEqual(rl("libz.so"), "libz.so.1")
        self.assertEqual(rl("libdl.so"), "../../lib/libdl.so.2")
        self.assertEqual(rl("libamrnb.so.3"), "libamrnbcodec.so")
        self.assertEqual(rl("libSDL_mixer.so"), "libSDL_mixer-1.2.so.0")
        with open(os.path.join(lib, "libSDL12compat.so.0"), "rb") as f:
            self.assertEqual(f.read(), b"compat")
        self.assertFalse(os.path.islink(os.path.join(lib, "libSDL12compat.so.0")))

    def test_no_sdl12_compat(self):
        r = self.path("root")
        os.makedirs(os.path.join(r, "usr/lib"))
        os.makedirs(os.path.join(r, "lib"))
        with self.assertRaises(A.Failure):
            A.finish_tree(r, lambda m: None)


class TestAssemble(TmpCase):
    """The whole run, from a file:// mirror."""

    def setUp(self):
        super().setUp()
        compat = deb_bytes([(f"./usr/lib/{A.MA}/sdl12-compat/libSDL-1.2.so.1.2.60", b"compat"),
                            (f"./usr/lib/{A.MA}/sdl12-compat/libSDL-1.2.so.0", "->libSDL-1.2.so.1.2.60")])
        libc = deb_bytes([(f"./lib/{A.MA}/libc.so.6", b"libc"), (f"./lib/{A.MA}/libdl.so.2", b"dl")])
        lines = ["snapshot 20260711T101637Z"]
        for name, data in (("libsdl1.2-compat", compat), ("libc6", libc)):
            pool = f"pool/main/x/{name}_1_armel.deb"
            self.write("mirror/" + pool, data)
            lines.append(f"{name} 1 {len(data)} {sha(data)} {pool}")
        self.lock = self.write("lock", ("\n".join(lines) + "\n").encode())
        self.overlay = tar_bytes([("usr/lib/libSDL_mixer-1.2.so.0.10.1", b"palm mixer"),
                                  ("usr/lib/libSDL_mixer-1.2.so.0", "->libSDL_mixer-1.2.so.0.10.1"),
                                  ("usr/share/fonts/Prelude-Medium.ttf", b"font")])
        self.shims = tar_bytes([("pdk-run", b"#!/bin/sh\n"),
                                ("sysroot/usr/lib/libpdl.so", b"pdl"),
                                ("sysroot/usr/lib/libSDL-1.2.so.0", b"shim"),
                                ("sysroot/usr/lib/libGLES_CM.so", b"gles")])
        self.write("overlay.tar.xz", self.overlay)
        self.write("shims.tar.xz", self.shims)
        self.dest = self.path("pdk")

    def args(self, **kw):
        a = ["--dest", self.dest, "--lock", self.lock, "--mirror", "file://" + self.path("mirror"),
             "--overlay", self.path("overlay.tar.xz"), "--overlay-sha256", sha(self.overlay),
             "--shims", "file://" + self.path("shims.tar.xz"), "--shims-sha256", sha(self.shims)]
        for k, v in kw.items():
            a[a.index("--" + k.replace("_", "-")) + 1] = v
        return a

    def run_main(self, argv):
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            rc = A.main(argv)
        return rc, out.getvalue()

    def test_installs_and_reinstalls(self):
        rc, out = self.run_main(self.args())
        self.assertEqual(rc, 0, out)
        lib = os.path.join(self.dest, "sysroot/usr/lib")
        with open(os.path.join(lib, "libSDL-1.2.so.0"), "rb") as f:
            self.assertEqual(f.read(), b"shim")          # the shim, not sdl12-compat's link
        with open(os.path.join(lib, "libSDL12compat.so.0"), "rb") as f:
            self.assertEqual(f.read(), b"compat")
        with open(os.path.join(lib, "libSDL_mixer.so"), "rb") as f:
            self.assertEqual(f.read(), b"palm mixer")
        self.assertTrue(os.access(os.path.join(self.dest, "pdk-run"), os.X_OK))
        self.assertTrue(os.path.isfile(os.path.join(self.dest, "installed.json")))
        self.assertFalse(os.path.exists(self.dest + ".new"))
        self.assertFalse(os.path.exists(self.dest + ".cache"))
        lines = [l for l in out.splitlines() if l.startswith("progress ")]
        pcts = [int(l.split()[1]) for l in lines]
        self.assertEqual(pcts, sorted(pcts))
        self.assertEqual(pcts[-1], 100)
        # again, over the first: replaced whole
        self.write("pdk/sysroot/stray", b"x")
        rc, out = self.run_main(self.args())
        self.assertEqual(rc, 0, out)
        self.assertFalse(os.path.exists(os.path.join(self.dest, "sysroot/stray")))
        self.assertFalse(os.path.exists(self.dest + ".old"))

    def test_a_stale_stage_is_cleared(self):
        self.write("pdk.new/sysroot/stray", b"from an interrupted run")
        rc, out = self.run_main(self.args())
        self.assertEqual(rc, 0, out)
        self.assertFalse(os.path.exists(os.path.join(self.dest, "sysroot/stray")))

    def test_shims_without_a_library_are_refused(self):
        shims = tar_bytes([("pdk-run", b"#!/bin/sh\n"), ("sysroot/usr/lib/libpdl.so", b"pdl"),
                           ("sysroot/usr/lib/libSDL-1.2.so.0", b"shim")])
        self.write("shims.tar.xz", shims)
        rc, out = self.run_main(self.args(shims_sha256=sha(shims)))
        self.assertEqual(rc, 1)
        self.assertIn("no libGLES_CM.so", out)
        self.assertFalse(os.path.exists(self.dest))

    def test_a_failed_run_keeps_what_was_installed(self):
        self.assertEqual(self.run_main(self.args())[0], 0)
        rc, out = self.run_main(self.args(shims_sha256="b" * 64))
        self.assertEqual(rc, 1)
        self.assertIn("error could not fetch pdk-luneos", out)
        self.assertTrue(os.path.isfile(os.path.join(self.dest, "sysroot/usr/lib/libpdl.so")))
        self.assertFalse(os.path.exists(os.path.join(self.dest, "sysroot/.new")))

    def test_falls_back_to_the_snapshot(self):
        # the main mirror has lost the files; the snapshot URL is file:// too
        os.makedirs(self.path("empty"))
        A.SNAPSHOT, saved = "file://" + self.path("mirror"), A.SNAPSHOT
        self.addCleanup(setattr, A, "SNAPSHOT", saved)
        rc, out = self.run_main(self.args(mirror="file://" + self.path("empty")))
        self.assertEqual(rc, 0, out)

    def test_overlay_none(self):
        rc, out = self.run_main(self.args(overlay="none", overlay_sha256=""))
        self.assertEqual(rc, 0, out)
        self.assertFalse(os.path.exists(os.path.join(self.dest, "sysroot/usr/share/fonts")))

    def test_bad_arguments(self):
        with contextlib.redirect_stderr(io.StringIO()):
            for kw in ({"shims_sha256": "xyz"}, {"overlay_sha256": "A" * 64}):
                with self.subTest(kw=kw), self.assertRaises(SystemExit):
                    A.main(self.args(**kw))


class TestProgress(unittest.TestCase):
    def test_bounded(self):
        p = Quiet(100)
        p.add(-50, "x")
        self.assertEqual(p.done, 0)
        p.add(500, "x")
        self.assertEqual(p.done, 100)
        self.assertEqual(p.reports[-1], 90)


if __name__ == "__main__":
    unittest.main(verbosity=1)
