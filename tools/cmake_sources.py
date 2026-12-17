"""Helpers for reading CMakeLists.txt together with its local include() modules."""

from __future__ import annotations

from pathlib import Path
import re


INCLUDE_RE = re.compile(
    r'^\s*include\(\s*"?(?:\$\{CMAKE_CURRENT_SOURCE_DIR\}/)?([^"\s)]+\.cmake)"?\s*\)\s*$'
)


def read_all_cmake_sources(root: Path) -> str:
    """Return CMakeLists.txt with local in-repo include(*.cmake) modules expanded."""
    root_path = Path(root).resolve()
    entry = root_path / "CMakeLists.txt"
    if not entry.is_file():
        return ""
    seen: set[Path] = set()

    def _expand(path: Path) -> str:
        resolved = path.resolve()
        if resolved in seen:
            return ""
        seen.add(resolved)
        chunks: list[str] = []
        for line in resolved.read_text(encoding="utf-8").splitlines(keepends=True):
            match = INCLUDE_RE.match(line)
            if match is not None:
                candidate = (root_path / match.group(1)).resolve()
                try:
                    candidate.relative_to(root_path)
                except ValueError:
                    candidate = None
                if candidate is not None and candidate.is_file():
                    chunks.append(_expand(candidate))
                    continue
            chunks.append(line)
        return "".join(chunks)

    return _expand(entry)
