#!/usr/bin/env -S python3.15 -E -S -B
"""Unit tests for tools/fetch_upstream.py (manifest parsing, SHA-256 verification, zip/tar traversal guards)."""

from __future__ import annotations

import hashlib
import io
import json
from pathlib import Path
import shutil
import subprocess
import tarfile
import tempfile
import unittest
from unittest import mock
import zipfile

from tools import fetch_upstream


class FetchUpstreamTest(unittest.TestCase):
    def test_parse_repo_manifest_packages(self) -> None:
        repo_root = Path(__file__).resolve().parent.parent.parent
        manifest = repo_root / "ports" / "upstream.json"
        specs = fetch_upstream.parse_manifest(manifest)
        self.assertIn("zlib", specs)
        self.assertIn("lua", specs)
        self.assertIn("sqlite", specs)
        self.assertIn("bmake", specs)
        self.assertIn("netbsd", specs)
        zlib_spec = specs["zlib"]
        self.assertIsInstance(zlib_spec, fetch_upstream.ArchivePackage)
        self.assertEqual(zlib_spec.version, "1.3.1")
        self.assertEqual(zlib_spec.archive_format, "tar.gz")
        self.assertEqual(zlib_spec.top_dir, "zlib-1.3.1")
        self.assertEqual(len(zlib_spec.sha256), 64)

    def test_cached_archive_extracts_and_rejects_bad_digest(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            cache = root / "cache"
            extract = root / "extract"
            cache.mkdir()

            archive = cache / "demo-1.0.tar.gz"
            with tarfile.open(archive, "w:gz") as tf:
                payload = b"hello upstream\n"
                info = tarfile.TarInfo("demo-1.0/hello.txt")
                info.size = len(payload)
                tf.addfile(info, io.BytesIO(payload))
            digest = hashlib.sha256(archive.read_bytes()).hexdigest()

            manifest = root / "upstream.json"
            manifest.write_text(
                json.dumps({
                    "schema_version": 1,
                    "packages": {
                        "demo": {
                            "version": "1.0",
                            "license": "MIT",
                            "kind": "archive",
                            "format": "tar.gz",
                            "filename": "demo-1.0.tar.gz",
                            "urls": ["https://invalid.example.invalid/demo-1.0.tar.gz"],
                            "sha256": digest,
                            "top_dir": "demo-1.0",
                        }
                    },
                }),
                encoding="utf-8",
            )
            out = fetch_upstream.ensure_package(root, manifest, "demo", cache, extract)
            self.assertEqual((out / "hello.txt").read_bytes(), b"hello upstream\n")

            # Corrupt cached file + bad downloaded bytes must fail SHA-256 verification deterministically.
            archive.write_bytes(b"corrupted")
            with mock.patch.object(
                fetch_upstream,
                "_download_file",
                side_effect=lambda _url, dst: dst.write_bytes(b"wrong-content"),
            ):
                with self.assertRaises(RuntimeError):
                    fetch_upstream.ensure_package(root, manifest, "demo", cache, root / "extract2")

    def test_safe_extract_rejects_traversal_in_zip_and_tar(self) -> None:
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            bad_zip = root / "evil.zip"
            with zipfile.ZipFile(bad_zip, "w") as zf:
                zf.writestr("../escape.txt", "nope")
            with self.assertRaises(ValueError):
                fetch_upstream.safe_extract_archive(bad_zip, "zip", root / "out_zip")

            bad_tar = root / "evil.tar.gz"
            with tarfile.open(bad_tar, "w:gz") as tf:
                info = tarfile.TarInfo("../escape.txt")
                info.size = 4
                tf.addfile(info, io.BytesIO(b"nope"))
            with self.assertRaises(ValueError):
                fetch_upstream.safe_extract_archive(bad_tar, "tar.gz", root / "out_tar")

            # Escaping tar symlink must be rejected.
            bad_sym = root / "evil_sym.tar.gz"
            with tarfile.open(bad_sym, "w:gz") as tf:
                info = tarfile.TarInfo("pkg/link")
                info.type = tarfile.SYMTYPE
                info.linkname = "../../outside.txt"
                tf.addfile(info)
            with self.assertRaises(ValueError):
                fetch_upstream.safe_extract_archive(bad_sym, "tar.gz", root / "out_sym")

            # Escaping nested tar hardlink (hardlinks resolve relative to dest_dir, NOT member parent).
            bad_hl = root / "evil_hl.tar.gz"
            with tarfile.open(bad_hl, "w:gz") as tf:
                info = tarfile.TarInfo("a/b/evil")
                info.type = tarfile.LNKTYPE
                info.linkname = "../outside.txt"
                tf.addfile(info)
            with self.assertRaises(ValueError):
                fetch_upstream.safe_extract_archive(bad_hl, "tar.gz", root / "out_hl")

            # Zip member with Unix symlink external_attr (0o120000) must be rejected.
            bad_zsym = root / "evil_sym.zip"
            with zipfile.ZipFile(bad_zsym, "w") as zf:
                zi = zipfile.ZipInfo("pkg/link")
                zi.external_attr = (0o120777) << 16
                zf.writestr(zi, "../../outside.txt")
            with self.assertRaises(ValueError):
                fetch_upstream.safe_extract_archive(bad_zsym, "zip", root / "out_zsym")

            # Non-HTTPS URL in manifest must be rejected.
            bad_manifest = root / "http.json"
            bad_manifest.write_text(
                json.dumps({
                    "schema_version": 1,
                    "packages": {
                        "demo": {
                            "version": "1.0",
                            "license": "MIT",
                            "kind": "archive",
                            "format": "tar.gz",
                            "filename": "demo.tar.gz",
                            "urls": ["http://example.com/demo.tar.gz"],
                            "sha256": "0" * 64,
                            "top_dir": "demo",
                        }
                    },
                }),
                encoding="utf-8",
            )
            with self.assertRaises(ValueError):
                fetch_upstream.parse_manifest(bad_manifest)

    def test_git_sparse_manifest_guards(self) -> None:
        base_pkg = {
            "version": "10",
            "license": "BSD-3-Clause",
            "kind": "git_sparse",
            "url": "https://example.invalid/netbsd.git",
            "commit": "a" * 40,
            "sparse_paths": ["bin/sh"],
        }
        bad_variants = [
            {**base_pkg, "url": "http://example.invalid/netbsd.git"},
            {**base_pkg, "commit": "1234"},
            {**base_pkg, "commit": "g" * 40},
            {**base_pkg, "sparse_paths": []},
            {**base_pkg, "sparse_paths": ["../etc"]},
            {**base_pkg, "sparse_paths": [".git"]},
            {**base_pkg, "sparse_paths": ["bin/./sh"]},
            {**base_pkg, "sparse_paths": ["bin/*"]},
            {**base_pkg, "sparse_paths": ["!bin/sh"]},
            {**base_pkg, "sparse_paths": ["bin/sh\n/etc"]},
            {**base_pkg, "sparse_paths": ["bin\\sh"]},
        ]
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for idx, entry in enumerate(bad_variants):
                mpath = root / f"bad_{idx}.json"
                mpath.write_text(
                    json.dumps({"schema_version": 1, "packages": {"nb": entry}}),
                    encoding="utf-8",
                )
                with self.assertRaises(ValueError, msg=f"variant {idx} should fail: {entry}"):
                    fetch_upstream.parse_manifest(mpath)

    def test_git_sparse_fetch_cache_and_dirty_invalidation(self) -> None:
        git = shutil.which("git")
        if git is None:
            self.skipTest("git not available")
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            work = root / "work"
            bare = root / "origin.git"
            cache = root / "cache"
            extract = root / "extract"
            work.mkdir()

            def _git(cwd: Path, *args: str) -> str:
                return subprocess.run(
                    [git, "-C", str(cwd), *args],
                    stdout=subprocess.PIPE,
                    stderr=subprocess.PIPE,
                    text=True,
                    check=True,
                ).stdout.strip()

            _git(work, "init", "--quiet")
            _git(work, "config", "user.email", "test@micros.invalid")
            _git(work, "config", "user.name", "micros-test")
            (work / "bin" / "demo").mkdir(parents=True)
            (work / "bin" / "demo" / "hello.c").write_text("int main(void) { return 0; }\n", encoding="ascii")
            (work / "external" / "bsd" / "sub").mkdir(parents=True)
            (work / "external" / "bsd" / "sub" / "nested.c").write_text("int x = 1;\n", encoding="ascii")
            (work / "other").mkdir()
            (work / "other" / "ignored.txt").write_text("ignored\n", encoding="ascii")
            _git(work, "add", ".")
            _git(work, "commit", "--quiet", "-m", "initial")
            commit = _git(work, "rev-parse", "HEAD").lower()

            subprocess.run([git, "clone", "--quiet", "--bare", str(work), str(bare)], check=True)
            _git(bare, "config", "uploadpack.allowFilter", "true")
            _git(bare, "config", "uploadpack.allowAnySHA1InWant", "true")

            pkg = fetch_upstream.GitSparsePackage(
                name="demo",
                version="1.0",
                license_name="BSD-3-Clause",
                url=bare.as_uri(),
                commit=commit,
                sparse_paths=("bin/demo", "external/bsd/sub"),
            )
            out1 = fetch_upstream.fetch_git_sparse_package(pkg, cache, extract)
            self.assertEqual(out1, cache / f"demo-{commit[:12]}")
            self.assertTrue((out1 / "bin" / "demo" / "hello.c").is_file())
            self.assertTrue((out1 / "external" / "bsd" / "sub" / "nested.c").is_file())
            self.assertFalse((out1 / "other").exists())

            # Second call with remote removed must hit the verified clean cache offline.
            bare_backup = root / "origin.bak.git"
            bare.rename(bare_backup)
            out2 = fetch_upstream.fetch_git_sparse_package(pkg, cache, root / "extract2")
            self.assertEqual(out2, out1)

            # Dirtying a tracked file or adding an unexpected untracked file invalidates cache.
            (out1 / "bin" / "demo" / "hello.c").write_text("tampered\n", encoding="ascii")
            (out1 / "injected.txt").write_text("nope\n", encoding="ascii")
            bare_backup.rename(bare)
            out3 = fetch_upstream.fetch_git_sparse_package(pkg, cache, root / "extract3")
            self.assertEqual(out3, out1)
            self.assertEqual(
                (out3 / "bin" / "demo" / "hello.c").read_text(encoding="ascii"),
                "int main(void) { return 0; }\n",
            )
            self.assertFalse((out3 / "injected.txt").exists())

            # Wrong commit SHA must fail cleanly without leaving temp directories behind.
            bad_pkg = fetch_upstream.GitSparsePackage(
                name="demo",
                version="1.0",
                license_name="BSD-3-Clause",
                url=bare.as_uri(),
                commit="f" * 40,
                sparse_paths=("bin/demo",),
            )
            with self.assertRaises((subprocess.CalledProcessError, RuntimeError)):
                fetch_upstream.fetch_git_sparse_package(bad_pkg, cache, root / "extract4")
            self.assertEqual([p for p in cache.iterdir() if p.name.startswith(".demo-")], [])


if __name__ == "__main__":
    unittest.main()
