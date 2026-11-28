#!/usr/bin/env python3
"""Regression tests for IPSFS image sync: files AND empty directories survive."""
from __future__ import annotations
import tempfile
from pathlib import Path
import argparse
import ipsfs_sync as sync


def require(condition: bool, message: str) -> None:
    if not condition:
        raise RuntimeError(message)


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="ipsos-sync-dirs-") as td:
        root = Path(td)
        image = root / "ipsos.img"
        image.write_bytes(bytes((sync.START_LBA + sync.V3_BLOCKS) * sync.SECTOR))
        initial_files = {
            "/programs/demo.txt": b"demo\n",
            "/sys/config.ini": b"mode=test\n",
            "/usr/include/ipsos.h": b"#define IPSOS 1\n",
            "/apps/example.c": b"int main(void){return 0;}\n",
            "/usr/include/large-single.bin": bytes((i % 251 for i in range(120 * sync.SECTOR))),
            "/var/large-double.bin": bytes((i % 239 for i in range(245 * sync.SECTOR))),
        }
        initial_dirs = {
            "/", "/programs", "/programs/empty", "/sys", "/usr",
            "/usr/include", "/apps", "/empty-old-dir",
        }
        sync.rebuild_v3(image, initial_files, initial_dirs)
        loaded_files, loaded_dirs = sync.load_volume(image)
        require(loaded_files == initial_files, "initial file round-trip failed")
        for path in initial_dirs:
            require(path in loaded_dirs, f"directory lost on round-trip: {path}")

        # Host-to-image must preserve directories/files outside /src/IPSOS and
        # also transport empty directories from the host project tree.
        project = root / "project"
        (project / "src" / "kernel").mkdir(parents=True)
        (project / "src" / "empty-module-dir").mkdir(parents=True)
        (project / "Makefile").write_text("all:\n\t@true\n", encoding="utf-8")
        (project / "Buildfile").write_text("# empty test manifest\n", encoding="utf-8")
        (project / "src" / "kernel" / "kernel.c").write_text("void kernel(void){}\n", encoding="utf-8")
        args = argparse.Namespace(image=str(image), project=str(project), force=True)
        sync.command_to(args)
        require(sync.command_check(args) == 0,
                "sync-check reports a false mismatch after a successful host-to-image sync")
        loaded_files, loaded_dirs = sync.load_volume(image)
        require(loaded_files["/programs/demo.txt"] == b"demo\n", "programs file was lost")
        require(loaded_files["/sys/config.ini"] == b"mode=test\n", "sys file was lost")
        require(loaded_files["/usr/include/ipsos.h"] == b"#define IPSOS 1\n", "usr file was lost")
        require(len(loaded_files["/usr/include/large-single.bin"]) == 120 * sync.SECTOR,
                "single-indirect file was lost")
        require(len(loaded_files["/var/large-double.bin"]) == 245 * sync.SECTOR,
                "double-indirect file was lost")
        require("/empty-old-dir" in loaded_dirs, "pre-existing empty root directory was lost")
        require("/programs/empty" in loaded_dirs, "pre-existing nested empty directory was lost")
        require("/src/IPSOS/src/empty-module-dir" in loaded_dirs, "empty host source directory was not copied")
        require("/apps" in loaded_dirs and "/programs" in loaded_dirs and "/sys" in loaded_dirs and "/usr" in loaded_dirs,
                "required IPSOS root directories are missing")

        # Repair mode recreates the named system roots without touching files.
        sync.command_repair_dirs(args)
        loaded_files, loaded_dirs = sync.load_volume(image)
        require(loaded_files["/programs/demo.txt"] == b"demo\n", "repair-dirs modified an existing file")
        require("/programs" in loaded_dirs and "/sys" in loaded_dirs and "/usr" in loaded_dirs,
                "repair-dirs did not restore root layout")

        # Guest-to-host must not delete host-only source files.
        extra = project / "host-only.txt"
        extra.write_text("keep me\n", encoding="utf-8")
        sync.command_from(args)
        require(extra.exists() and extra.read_text(encoding="utf-8") == "keep me\n",
                "sync-from-image deleted a host-only file")

    print("SYNC DIRECTORY TEST: PASS (empty dirs, root dirs, external files, indirect/double-indirect files, safe import)")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
