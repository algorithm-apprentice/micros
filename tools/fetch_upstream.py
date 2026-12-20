#!/usr/bin/env -S python3.15 -E -S -B
"""Fetch, SHA-256 verify, and safely extract unmodified upstream sources per ports/upstream.json."""

from __future__ import annotations

import argparse
from dataclasses import dataclass
import hashlib
import json
import os
from pathlib import Path
import shutil
import ssl
import subprocess
import sys
import tarfile
import tempfile
import urllib.request
import zipfile


@dataclass(frozen=True)
class SubmodulePackage:
    name: str
    version: str
    license_name: str
    rel_path: str
    manifest_rel_path: str


@dataclass(frozen=True)
class ArchivePackage:
    name: str
    version: str
    license_name: str
    archive_format: str
    filename: str
    urls: tuple[str, ...]
    sha256: str
    top_dir: str


@dataclass(frozen=True)
class GitSparsePackage:
    name: str
    version: str
    license_name: str
    url: str
    commit: str
    sparse_paths: tuple[str, ...]


PackageSpec = SubmodulePackage | ArchivePackage | GitSparsePackage


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fp:
        while True:
            chunk = fp.read(65536)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def parse_manifest(manifest_path: Path) -> dict[str, PackageSpec]:
    data = json.loads(manifest_path.read_text(encoding="utf-8"))
    if data.get("schema_version") != 1 or not isinstance(data.get("packages"), dict):
        raise ValueError(f"invalid upstream manifest schema: {manifest_path}")
    specs: dict[str, PackageSpec] = {}
    for name, entry in data["packages"].items():
        kind = entry.get("kind")
        if kind == "submodule":
            specs[name] = SubmodulePackage(
                name=name,
                version=str(entry["version"]),
                license_name=str(entry["license"]),
                rel_path=str(entry["path"]),
                manifest_rel_path=str(entry["manifest"]),
            )
        elif kind == "archive":
            urls = tuple(str(u) for u in entry["urls"])
            if not urls:
                raise ValueError(f"package {name!r} has empty urls list")
            for u in urls:
                if not u.startswith("https://"):
                    raise ValueError(f"package {name!r} URL must use https://: {u!r}")
            digest = str(entry["sha256"]).lower()
            if len(digest) != 64 or any(c not in "0123456789abcdef" for c in digest):
                raise ValueError(f"package {name!r} has invalid sha256: {digest!r}")
            specs[name] = ArchivePackage(
                name=name,
                version=str(entry["version"]),
                license_name=str(entry["license"]),
                archive_format=str(entry["format"]),
                filename=str(entry["filename"]),
                urls=urls,
                sha256=digest,
                top_dir=str(entry["top_dir"]),
            )
        elif kind == "git_sparse":
            url = str(entry["url"])
            if not url.startswith("https://"):
                raise ValueError(f"package {name!r} git URL must use https://: {url!r}")
            commit = str(entry["commit"]).lower()
            if len(commit) != 40 or any(c not in "0123456789abcdef" for c in commit):
                raise ValueError(f"package {name!r} has invalid git commit SHA: {commit!r}")
            raw_paths = entry.get("sparse_paths")
            if not isinstance(raw_paths, list) or not raw_paths:
                raise ValueError(f"package {name!r} requires non-empty sparse_paths")
            sparse_paths: list[str] = []
            for p in raw_paths:
                raw_p = str(p)
                if (
                    not raw_p
                    or raw_p.startswith("!")
                    or any(ch in raw_p for ch in ("\\", "\n", "\r", "*", "?", "[", "]"))
                ):
                    raise ValueError(f"package {name!r} has unsafe sparse path: {p!r}")
                sp = raw_p.strip("/")
                segs = sp.split("/") if sp else []
                if not segs or any(seg in ("", ".", "..", ".git") for seg in segs):
                    raise ValueError(f"package {name!r} has unsafe sparse path: {p!r}")
                sparse_paths.append(sp)
            specs[name] = GitSparsePackage(
                name=name,
                version=str(entry["version"]),
                license_name=str(entry["license"]),
                url=url,
                commit=commit,
                sparse_paths=tuple(sparse_paths),
            )
        else:
            raise ValueError(f"unsupported package kind {kind!r} for {name!r}")
    return specs


def verify_submodule_package(repo_root: Path, pkg: SubmodulePackage) -> Path:
    src_dir = (repo_root / pkg.rel_path).resolve()
    manifest_file = (repo_root / pkg.manifest_rel_path).resolve()
    if not src_dir.is_dir():
        raise FileNotFoundError(
            f"submodule directory missing for {pkg.name}: {src_dir} "
            "(run 'git submodule update --init --recursive')"
        )
    if not manifest_file.is_file():
        raise FileNotFoundError(f"checksum manifest missing for {pkg.name}: {manifest_file}")

    checked = 0
    for raw_line in manifest_file.read_text(encoding="utf-8").splitlines():
        line = raw_line.strip()
        parts = line.split()
        if len(parts) == 2 and len(parts[0]) == 64 and all(c in "0123456789abcdef" for c in parts[0]):
            expected, fname = parts
            cand = src_dir / fname
            if not cand.is_file() and (src_dir / "test" / fname).is_file():
                cand = src_dir / "test" / fname
            if not cand.is_file():
                raise FileNotFoundError(f"manifest file missing in {src_dir}: {fname}")
            actual = sha256_file(cand)
            if actual != expected:
                raise ValueError(
                    f"SHA-256 mismatch for {pkg.name}/{fname}: expected {expected}, got {actual}"
                )
            checked += 1
    if checked == 0:
        raise ValueError(f"no SHA-256 entries found in {manifest_file}")
    return src_dir


def _clean_tls_env() -> dict[str, str]:
    env = dict(os.environ)
    for var in ("OPENSSL_CONF", "SSL_CERT_FILE", "SSL_CERT_DIR"):
        if env.get(var) == "/dev/null":
            env.pop(var, None)
    return env


def _download_file(url: str, dst: Path) -> None:
    if not url.startswith("https://"):
        raise ValueError(f"refusing non-HTTPS upstream URL: {url!r}")
    curl = shutil.which("curl")
    if curl is not None:
        proc = subprocess.run(
            [
                curl, "-fsSL", "--proto", "=https", "--tlsv1.2",
                "--retry", "3", "--connect-timeout", "20", "--max-time", "120",
                "-o", str(dst), "--", url,
            ],
            env=_clean_tls_env(),
            stdout=subprocess.PIPE,
            stderr=subprocess.PIPE,
            text=True,
            check=False,
        )
        if proc.returncode != 0:
            raise RuntimeError(f"curl download failed for {url}: {proc.stderr.strip()}")
        return

    cafile = None
    for cand in ("/etc/ssl/certs/ca-certificates.crt", "/etc/ssl/cert.pem"):
        if Path(cand).is_file():
            cafile = cand
            break
    ctx = ssl.create_default_context(cafile=cafile) if cafile else ssl.create_default_context()
    req = urllib.request.Request(url, headers={"User-Agent": "micros-fetch-upstream/1.0"})
    with urllib.request.urlopen(req, timeout=120, context=ctx) as resp, dst.open("wb") as out:
        shutil.copyfileobj(resp, out)


def _check_safe_member_path(dest_root: Path, member_name: str) -> Path:
    if not member_name or member_name.startswith("/") or "\\" in member_name:
        raise ValueError(f"unsafe archive member path: {member_name!r}")
    parts = Path(member_name).parts
    if any(p in ("..", "") for p in parts):
        raise ValueError(f"path traversal in archive member: {member_name!r}")
    resolved = (dest_root / member_name).resolve()
    root_resolved = dest_root.resolve()
    if resolved != root_resolved and root_resolved not in resolved.parents:
        raise ValueError(f"archive member escapes destination root: {member_name!r}")
    return resolved


def safe_extract_archive(archive_path: Path, archive_format: str, dest_dir: Path) -> None:
    dest_dir.mkdir(parents=True, exist_ok=True)
    if archive_format == "tar.gz":
        root_resolved = dest_dir.resolve()
        with tarfile.open(archive_path, "r:gz") as tf:
            for member in tf.getmembers():
                _check_safe_member_path(dest_dir, member.name)
                if member.issym() or member.islnk():
                    if (
                        not member.linkname
                        or member.linkname.startswith("/")
                        or "\\" in member.linkname
                    ):
                        raise ValueError(
                            f"unsafe archive link target: {member.name!r} -> {member.linkname!r}"
                        )
                    # Symlinks resolve relative to member parent; tar hardlinks resolve relative to dest_dir.
                    base = (dest_dir / Path(member.name).parent) if member.issym() else dest_dir
                    target = (base / member.linkname).resolve()
                    if target != root_resolved and root_resolved not in target.parents:
                        raise ValueError(
                            f"archive link escapes destination root: {member.name!r} -> {member.linkname!r}"
                        )
                elif not (member.isdir() or member.isreg()):
                    raise ValueError(f"unsupported special file in archive: {member.name!r}")
            tf.extractall(dest_dir, filter="data")
    elif archive_format == "zip":
        with zipfile.ZipFile(archive_path, "r") as zf:
            for info in zf.infolist():
                _check_safe_member_path(dest_dir, info.filename)
                # Reject symlinks encoded in Unix external attributes (0120000).
                unix_mode = (info.external_attr >> 16) & 0o170000
                if unix_mode == 0o120000:
                    raise ValueError(f"symlink member disallowed in zip archive: {info.filename!r}")
            zf.extractall(dest_dir)
    else:
        raise ValueError(f"unsupported archive format: {archive_format!r}")


def fetch_archive_package(pkg: ArchivePackage, cache_dir: Path, extract_root: Path) -> Path:
    cache_dir.mkdir(parents=True, exist_ok=True)
    cached = cache_dir / pkg.filename

    if cached.is_file():
        actual = sha256_file(cached)
        if actual != pkg.sha256:
            cached.unlink()
    if not cached.is_file():
        last_err: Exception | None = None
        for url in pkg.urls:
            with tempfile.NamedTemporaryFile(dir=cache_dir, prefix=f".{pkg.filename}.", delete=False) as tf:
                tmp_path = Path(tf.name)
            try:
                _download_file(url, tmp_path)
                actual = sha256_file(tmp_path)
                if actual != pkg.sha256:
                    raise ValueError(
                        f"SHA-256 mismatch for {url}: expected {pkg.sha256}, got {actual}"
                    )
                os.replace(tmp_path, cached)
                last_err = None
                break
            except Exception as err:
                last_err = err
                if tmp_path.exists():
                    tmp_path.unlink()
        if last_err is not None:
            raise RuntimeError(f"failed to fetch {pkg.name} ({pkg.version}): {last_err}") from last_err

    pkg_dir = extract_root / pkg.name
    stamp = pkg_dir / ".micros-extracted.sha256"
    top_path = pkg_dir / pkg.top_dir
    if stamp.is_file() and top_path.is_dir() and stamp.read_text(encoding="ascii").strip() == pkg.sha256:
        return top_path

    if pkg_dir.exists():
        shutil.rmtree(pkg_dir)
    safe_extract_archive(cached, pkg.archive_format, pkg_dir)
    if not top_path.is_dir():
        raise RuntimeError(f"expected extracted top_dir missing: {top_path}")
    stamp.write_text(pkg.sha256 + "\n", encoding="ascii")
    return top_path


def _sparse_fingerprint(pkg: GitSparsePackage) -> str:
    payload = f"{pkg.commit}\n" + "\n".join(pkg.sparse_paths) + "\n"
    return hashlib.sha256(payload.encode("ascii")).hexdigest()


def _rmtree_force(path: Path) -> None:
    def _onexc(_func: object, target: str, _exc: BaseException) -> None:
        os.chmod(target, 0o700)
        if os.path.isdir(target):
            os.rmdir(target)
        else:
            os.unlink(target)

    shutil.rmtree(path, onexc=_onexc)


def _is_clean_sparse_checkout(
    git: str,
    cand: Path,
    pkg: GitSparsePackage,
    stamp_name: str,
    fp: str,
) -> bool:
    stamp = cand / stamp_name
    if not (cand / ".git").is_dir() or not stamp.is_file():
        return False
    try:
        if stamp.read_text(encoding="ascii").strip() != fp:
            return False
    except (OSError, UnicodeDecodeError):
        return False
    head = subprocess.run(
        [git, "-C", str(cand), "rev-parse", "HEAD"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=False,
    )
    if head.returncode != 0 or head.stdout.strip().lower() != pkg.commit:
        return False
    status = subprocess.run(
        [git, "-C", str(cand), "status", "--porcelain", "--untracked-files=all"],
        stdout=subprocess.PIPE,
        stderr=subprocess.PIPE,
        text=True,
        check=False,
    )
    if status.returncode != 0:
        return False
    expected_untracked = f"?? {stamp_name}"
    for line in status.stdout.splitlines():
        if line and line != expected_untracked:
            return False
    for rel in pkg.sparse_paths:
        if not (cand / rel).is_dir():
            return False
    return True


def fetch_git_sparse_package(pkg: GitSparsePackage, cache_dir: Path, extract_root: Path) -> Path:
    git = shutil.which("git")
    if git is None:
        raise FileNotFoundError("git is required to fetch git_sparse upstream packages")
    env = _clean_tls_env()
    fp = _sparse_fingerprint(pkg)

    cached_repo = cache_dir / f"{pkg.name}-{pkg.commit[:12]}"
    target = extract_root / pkg.name
    stamp_name = ".micros-git-sparse.sha256"

    for cand in (target, cached_repo):
        if _is_clean_sparse_checkout(git, cand, pkg, stamp_name, fp):
            return cand

    cache_dir.mkdir(parents=True, exist_ok=True)
    tmp_dir = Path(tempfile.mkdtemp(dir=cache_dir, prefix=f".{pkg.name}-"))
    try:
        subprocess.run([git, "-C", str(tmp_dir), "init", "--quiet"], check=True)
        subprocess.run([git, "-C", str(tmp_dir), "remote", "add", "origin", pkg.url], check=True)
        subprocess.run([git, "-C", str(tmp_dir), "config", "core.sparseCheckout", "true"], check=True)
        subprocess.run([git, "-C", str(tmp_dir), "config", "core.sparseCheckoutCone", "true"], check=True)
        sparse_lines = ["/*", "!/*/", *(f"/{p}/" for p in pkg.sparse_paths)]
        (tmp_dir / ".git" / "info" / "sparse-checkout").write_text(
            "\n".join(sparse_lines) + "\n", encoding="ascii"
        )
        subprocess.run(
            [git, "-C", str(tmp_dir), "fetch", "--quiet", "--depth=1", "--filter=blob:none", "origin", pkg.commit],
            env=env,
            check=True,
        )
        subprocess.run([git, "-C", str(tmp_dir), "checkout", "--quiet", "FETCH_HEAD"], env=env, check=True)
        head_out = subprocess.run(
            [git, "-C", str(tmp_dir), "rev-parse", "HEAD"],
            stdout=subprocess.PIPE,
            text=True,
            check=True,
        ).stdout.strip().lower()
        if head_out != pkg.commit:
            raise RuntimeError(f"git commit mismatch for {pkg.name}: expected {pkg.commit}, got {head_out}")
        for rel in pkg.sparse_paths:
            if not (tmp_dir / rel).is_dir():
                raise RuntimeError(f"expected sparse path missing after checkout: {pkg.name}/{rel}")
        (tmp_dir / stamp_name).write_text(fp + "\n", encoding="ascii")
        if not _is_clean_sparse_checkout(git, tmp_dir, pkg, stamp_name, fp):
            raise RuntimeError(f"fresh git_sparse checkout failed cleanliness check for {pkg.name}")
        if cached_repo.exists():
            _rmtree_force(cached_repo)
        os.replace(tmp_dir, cached_repo)
    except Exception:
        if tmp_dir.exists():
            _rmtree_force(tmp_dir)
        raise
    return cached_repo


def ensure_package(
    repo_root: Path,
    manifest_path: Path,
    package_name: str,
    cache_dir: Path,
    extract_root: Path,
) -> Path:
    specs = parse_manifest(manifest_path)
    if package_name not in specs:
        raise KeyError(f"unknown upstream package {package_name!r}; known: {sorted(specs)}")
    spec = specs[package_name]
    if isinstance(spec, SubmodulePackage):
        return verify_submodule_package(repo_root, spec)
    if isinstance(spec, GitSparsePackage):
        return fetch_git_sparse_package(spec, cache_dir, extract_root)
    return fetch_archive_package(spec, cache_dir, extract_root)


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--repo-root", type=Path, default=Path(__file__).resolve().parent.parent)
    parser.add_argument("--manifest", type=Path, default=None)
    parser.add_argument("--cache-dir", type=Path, required=True)
    parser.add_argument("--extract-dir", type=Path, required=True)
    parser.add_argument("--package", action="append", required=True)
    args = parser.parse_args(argv)

    repo_root = args.repo_root.resolve()
    manifest = (args.manifest or (repo_root / "ports" / "upstream.json")).resolve()
    cache_override = os.environ.get("MICROS_UPSTREAM_CACHE")
    cache_dir = Path(cache_override).resolve() if cache_override else args.cache_dir.resolve()
    extract_dir = args.extract_dir.resolve()

    for pkg in args.package:
        path = ensure_package(repo_root, manifest, pkg, cache_dir, extract_dir)
        print(f"{pkg}={path}")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
