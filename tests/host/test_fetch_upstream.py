#!/usr/bin/env -S python3.15 -E -S -B
"""Unit tests for tools/fetch_upstream.py (manifest parsing, SHA-256 verification, zip/tar traversal guards)."""

from __future__ import annotations

import hashlib
import io
import json
from pathlib import Path
import tarfile
import tempfile
import unittest
from unittest import mock
import zipfile

from tools import fetch_upstream


class FetchUpstreamTest(unittest.TestCase):
    def test_parse_repo_manifest_and_verify_zlib_submodule(self) -> None:
        repo_root = Path(__file__).resolve().parent.parent.parent
        manifest = repo_root / "ports" / "upstream.json"
        specs = fetch_upstream.parse_manifest(manifest)
        self.assertIn("zlib", specs)
        self.assertIn("lua", specs)
        self.assertIn("sqlite", specs)
        zlib_path = fetch_upstream.ensure_package(
            repo_root,
            manifest,
            "zlib",
            repo_root / "build",
            repo_root / "build",
        )
        self.assertTrue((zlib_path / "zlib.h").is_file())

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


if __name__ == "__main__":
    unittest.main()
