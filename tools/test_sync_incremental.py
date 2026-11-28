#!/usr/bin/env python3
"""Prove sync-to-image updates only changed IPSFS sectors and keeps user data."""
from __future__ import annotations
import argparse
import tempfile
from pathlib import Path
import sys
import ipsfs_sync as sync


def require(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def changed_sectors(a: bytes, b: bytes) -> list[int]:
    require(len(a) == len(b), "image size changed")
    return [i // sync.SECTOR for i in range(0, len(a), sync.SECTOR)
            if a[i:i + sync.SECTOR] != b[i:i + sync.SECTOR]]


def make_project(root: Path) -> Path:
    project = root / "project"
    (project / "src" / "kernel").mkdir(parents=True)
    (project / "tools").mkdir()
    (project / "src" / "empty-subdir").mkdir()
    (project / "Buildfile").write_text("CC src/kernel/main.c\n", encoding="utf-8")
    (project / "Makefile").write_text("all:\n\t@true\n", encoding="utf-8")
    (project / "src" / "kernel" / "main.c").write_text("int main(void) { return 7; }\n", encoding="utf-8")
    (project / "tools" / "helper.py").write_text("VALUE = 7\n", encoding="utf-8")
    return project


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="ipsos-incremental-sync-") as td:
        root = Path(td)
        image = root / "ipsos.img"
        image.write_bytes(bytes((sync.START_LBA + sync.V3_BLOCKS) * sync.SECTOR))
        user_files = {
            "/apps/file-manager.app": b"user app" * 200,
            "/programs/editor": b"editor data" * 100,
            "/sys/config.ini": b"theme=dark\n",
            "/usr/include/custom.h": b"#define USER_HEADER 1\n",
            "/home/notes.txt": b"important notes remain byte-identical\n",
        }
        user_dirs = {"/apps", "/programs", "/sys", "/usr", "/usr/include",
                     "/home", "/home/empty", "/var", "/var/cache"}
        old_project = {
            "/src/IPSOS/Buildfile": b"old manifest\n",
            "/src/IPSOS/obsolete.c": b"old file\n",
        }
        old_dirs = {"/src", "/src/IPSOS", "/src/IPSOS/src"}
        sync.rebuild_v3(image, {**user_files, **old_project}, user_dirs | old_dirs)
        before_files, before_dirs = sync.load_volume(image)
        before_image = image.read_bytes()
        require(before_files["/home/notes.txt"] == user_files["/home/notes.txt"], "fixture user data missing")

        project = make_project(root)
        args = argparse.Namespace(image=str(image), project=str(project), force=True)
        sync.command_to(args)
        after_image = image.read_bytes()
        diffs = changed_sectors(before_image, after_image)
        after_files, after_dirs = sync.load_volume(image)

        for path, data in user_files.items():
            require(after_files.get(path) == data, f"user file changed or lost: {path}")
        for path in user_dirs | {"/", "/src", "/src/IPSOS", "/src/IPSOS/src",
                                "/src/IPSOS/src/kernel", "/src/IPSOS/src/empty-subdir",
                                "/src/IPSOS/tools"}:
            require(path in after_dirs, f"directory missing: {path}")
        require(after_files.get("/src/IPSOS/src/kernel/main.c") == b"int main(void) { return 7; }\n",
                "project source missing from /src/IPSOS")
        require(after_files.get("/src/IPSOS/tools/helper.py") == b"VALUE = 7\n",
                "project tool missing from /src/IPSOS")
        require("/src/IPSOS/obsolete.c" not in after_files, "stale source file was not pruned with force")
        require("/src" in after_dirs and "/src/IPSOS" in after_dirs, "source root hierarchy missing")
        require(len(diffs) < 200, f"too many sectors were rewritten: {len(diffs)}")
        require(all(sync.START_LBA <= s < sync.START_LBA + sync.V3_BLOCKS for s in diffs),
                "sync changed boot sectors outside IPSFS")
        require(sync.command_check(args) == 0, "sync-check failed after incremental update")

        # A second identical sync must not change any sector at all.
        stable = image.read_bytes()
        sync.command_to(args)
        require(image.read_bytes() == stable, "no-op sync wrote sectors")

        # Ensure top-level /src really appears in the filesystem root.
        sync.command_inspect(args)

    print("SYNC INCREMENTAL TEST: PASS (project installed at /src/IPSOS; user data preserved; only changed sectors written)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
