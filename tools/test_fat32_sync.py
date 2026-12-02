#!/usr/bin/env python3
"""Offline FAT32 kernel-host synchronizer regression tests."""
from __future__ import annotations

import argparse
import contextlib
import io
import shutil
import tempfile
from pathlib import Path

import fat32_sync as fat
import ipsfs_sync as legacy


def require(condition: bool, message: str) -> None:
    if not condition:
        raise AssertionError(message)


def make_project(root: Path) -> None:
    (root / "src" / "nested directory with spaces").mkdir(parents=True)
    (root / "examples").mkdir()
    (root / "Buildfile").write_text("CC src/main.c\n", encoding="utf-8")
    (root / "src" / "main.c").write_text("int main(void) { return 7; }\n", encoding="utf-8")
    (root / "src" / "nested directory with spaces" / "Привет мир.c").write_text(
        "/* UTF-8 long filename */\nint value = 42;\n", encoding="utf-8")
    (root / "examples" / "cube3d.c").write_bytes(b"\x00\x01\x02binary-safe\xff")
    (root / ".git").mkdir()
    (root / ".git" / "ignored.txt").write_text("skip", encoding="utf-8")
    (root / ".fat32-sync-backups").mkdir()
    (root / ".fat32-sync-backups" / "old-image.bak").write_bytes(b"must not enter guest source tree")
    (root / "src" / "fs").mkdir()
    (root / "src" / "fs" / "old-filesystem.c.legacy").write_text("archival only", encoding="utf-8")


def test_fresh_volume(root: Path) -> None:
    image = root / "fresh.img"
    image.write_bytes(bytes(64 * 1024 * 1024))
    project = root / "project"
    project.mkdir()
    make_project(project)

    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        fat.command_to(argparse.Namespace(image=str(image), project=str(project), force=True))
    text = out.getvalue()
    require("filesystem=blank -> FAT32" in text, "fresh image was not initialized as FAT32")
    require("BACKUP:" in text, "initial transactional write should back up the original image")
    with fat.Fat32Volume(image) as volume:
        files, _dirs = volume.read_tree()
        require("/src/IPSOS/.fat32-sync-backups/old-image.bak" not in files,
                "FAT32 image backup directory leaked into guest sources")
        require("/src/IPSOS/src/fs/old-filesystem.c.legacy" not in files,
                "archival legacy source leaked into guest sources")

    mbr = image.read_bytes()[:512]
    require(mbr[510:512] == b"\x55\xaa", "MBR signature missing")
    require(mbr[450] == 0x0C, "partition is not marked FAT32 LBA")
    require(not any(mbr[462:510]), "stale overlapping MBR partition entries survived")
    fsinfo = image.read_bytes()[(fat.PARTITION_START + 1) * 512:(fat.PARTITION_START + 2) * 512]
    require(int.from_bytes(fsinfo[488:492], "little") == 0xFFFFFFFF, "FSInfo must mark mutable free-space count as unknown")
    require(int.from_bytes(fsinfo[492:496], "little") == 0xFFFFFFFF, "FSInfo must mark next-free hint as unknown")

    with fat.Fat32Volume(image) as volume:
        files, dirs = volume.read_tree()
        require(volume.cluster_count >= fat.MIN_FAT32_CLUSTERS, "not a standards-compliant FAT32 cluster count")
        require(files["/src/IPSOS/src/main.c"] == (project / "src/main.c").read_bytes(), "main source round-trip failed")
        require(files["/src/IPSOS/src/nested directory with spaces/Привет мир.c"] ==
                (project / "src/nested directory with spaces/Привет мир.c").read_bytes(), "LFN/UTF-8 round-trip failed")
        require(files["/src/IPSOS/examples/cube3d.c"].startswith(b"\x00\x01\x02"), "binary file was not preserved")
        require("/src/IPSOS/src/nested directory with spaces" in dirs, "nested directory missing")

    require(fat.command_check(argparse.Namespace(image=str(image), project=str(project))) == 0,
            "fresh FAT32 sync-check failed")

    # A second partition entry would be wiped by a whole-volume rebuild; reject it.
    multi = root / "multi-partition.img"
    shutil.copy2(image, multi)
    with multi.open("r+b") as f:
        f.seek(446 + 16)
        entry = bytearray(16)
        entry[4] = 0x83
        entry[8:12] = (90000).to_bytes(4, "little")
        entry[12:16] = (1000).to_bytes(4, "little")
        f.write(entry)
    try:
        fat.command_to(argparse.Namespace(image=str(multi), project=str(project), force=True))
    except ValueError as exc:
        require("additional or conflicting MBR" in str(exc), "wrong multi-partition protection error")
    else:
        raise AssertionError("a second partition was not protected from overwrite")

    repeat = io.StringIO()
    with contextlib.redirect_stdout(repeat):
        fat.command_to(argparse.Namespace(image=str(image), project=str(project), force=False))
    require("DISK WRITES: 0 changed sectors" in repeat.getvalue(),
            "an unchanged FAT32 source tree should produce a no-op sync")

    # A host-only file must survive guest-to-host sync.
    (project / "host-only.txt").write_text("keep me", encoding="utf-8")
    with fat.Fat32Volume(image) as volume:
        files, dirs = volume.read_tree()
    require("/src/IPSOS/host-only.txt" not in files, "test setup accidentally synced host-only file")
    fat.command_from(argparse.Namespace(image=str(image), project=str(project)))
    require((project / "host-only.txt").read_text(encoding="utf-8") == "keep me", "sync-from deleted host-only file")

    # Deliberate host edit must be rejected unless --force is used.
    (project / "src/main.c").write_text("int main(void) { return 9; }\n", encoding="utf-8")
    try:
        fat.command_to(argparse.Namespace(image=str(image), project=str(project), force=False))
    except ValueError as exc:
        require("source trees differ" in str(exc), "wrong conflict error")
    else:
        raise AssertionError("host/guest conflict was not rejected")



def _create_v2_image(image: Path) -> dict[str, bytes]:
    """Create a tiny, structurally valid legacy IPSFS v2 volume."""
    image.write_bytes(bytes(64 * 1024 * 1024))
    magic = 0x49505346
    total_inodes = 128
    total_blocks = 18432
    super_area = bytearray(6 * 512)
    import struct
    struct.pack_into("<IIII", super_area, 0, magic, total_inodes, total_blocks, 1)
    inode_bitmap = bytearray(16)
    block_bitmap = bytearray((total_blocks + 7) // 8)
    for ino in (0, 1, 2, 3, 4, 5):
        inode_bitmap[ino // 8] |= 1 << (ino % 8)
    for block in range(134):
        block_bitmap[block // 8] |= 1 << (block % 8)
    for block in range(134, 139):
        block_bitmap[block // 8] |= 1 << (block % 8)
    super_area[16:32] = inode_bitmap
    super_area[32:32 + len(block_bitmap)] = block_bitmap

    def write_block(f, block: int, data: bytes) -> None:
        f.seek((fat.PARTITION_START + block) * 512)
        f.write(data.ljust(512, b"\0")[:512])

    def inode(typ: int, size: int, direct: list[int]) -> bytes:
        raw = bytearray(512)
        raw[0] = typ
        struct.pack_into("<I", raw, 4, size)
        struct.pack_into("<126I", raw, 8, *(direct + [0] * (126 - len(direct))))
        return bytes(raw)

    def dirblock(entries: list[tuple[int, str]]) -> bytes:
        raw = bytearray(512)
        for i, (ino, name) in enumerate(entries):
            encoded = name.encode("utf-8")
            struct.pack_into("<I28s", raw, i * 32, ino, encoded + b"\0" * (28 - len(encoded)))
        return bytes(raw)

    expected = {
        "/apps/cube3d.c": b"v2-app-data\x00\xff",
        "/df/notes.txt": b"v2-user-data-that-must-survive\n",
    }
    with image.open("r+b") as f:
        f.seek(fat.PARTITION_START * 512)
        f.write(super_area)
        # Inode table starts at legacy block 6; inode number n is block 6+n.
        write_block(f, 6 + 1, inode(2, 512, [134]))
        write_block(f, 6 + 2, inode(2, 512, [135]))
        write_block(f, 6 + 3, inode(2, 512, [136]))
        write_block(f, 6 + 4, inode(1, len(expected["/apps/cube3d.c"]), [137]))
        write_block(f, 6 + 5, inode(1, len(expected["/df/notes.txt"]), [138]))
        write_block(f, 134, dirblock([(2, "apps"), (3, "df")]))
        write_block(f, 135, dirblock([(4, "cube3d.c")]))
        write_block(f, 136, dirblock([(5, "notes.txt")]))
        write_block(f, 137, expected["/apps/cube3d.c"])
        write_block(f, 138, expected["/df/notes.txt"])
    return expected


def test_v3_migration(root: Path) -> None:
    image = root / "legacy-v2.img"
    image.write_bytes(bytes(64 * 1024 * 1024))
    old_tree = {
        "/apps/cube3d.c": b"legacy app source\n",
        "/df/notes.txt": b"user data that must survive\n",
    }
    legacy.rebuild_v3(image, old_tree, {"/apps", "/df"})
    project = root / "migration-project"
    project.mkdir()
    make_project(project)
    with image.open("r+b") as f:
        # The previous reader/migrator is also exercised by a valid v3 tree;
        # its version name in the report is part of the compatibility check.
        pass

    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        fat.command_to(argparse.Namespace(image=str(image), project=str(project), force=True))
    report = out.getvalue()
    require("IPSFS v3 -> FAT32" in report, "legacy IPSFS v3 migration path was not selected")
    require("BACKUP:" in report, "migration backup missing")
    with fat.Fat32Volume(image) as volume:
        files, dirs = volume.read_tree()
    require(files["/apps/cube3d.c"] == old_tree["/apps/cube3d.c"], "legacy app file was lost")
    require(files["/df/notes.txt"] == old_tree["/df/notes.txt"], "legacy user file was lost")
    require("/df" in dirs, "legacy empty/user directory was lost")
    require(files["/src/IPSOS/Buildfile"] == (project / "Buildfile").read_bytes(), "project not migrated")


def test_v2_migration(root: Path) -> None:
    image = root / "legacy-v2.img"
    old_tree = _create_v2_image(image)
    project = root / "v2-project"
    project.mkdir()
    make_project(project)
    out = io.StringIO()
    with contextlib.redirect_stdout(out):
        fat.command_to(argparse.Namespace(image=str(image), project=str(project), force=True))
    report = out.getvalue()
    require("IPSFS v2 -> FAT32" in report, "legacy IPSFS v2 migration path was not selected")
    with fat.Fat32Volume(image) as volume:
        files, dirs = volume.read_tree()
    for path, data in old_tree.items():
        require(files[path] == data, f"v2 migration lost {path}")
    require("/src/IPSOS" in dirs, "v2 migration did not add the source directory")


def test_unknown_blank_volume_fails_closed(root: Path) -> None:
    # The legacy format detector probes only the old IPSFS-sized prefix;
    # bytes in the remainder of the future FAT32 partition must still block format.
    image = root / "unknown-tail.img"
    image.write_bytes(bytes(64 * 1024 * 1024))
    with image.open("r+b") as f:
        f.seek(-512, 2)
        f.write(b"not-empty".ljust(512, b"!"))
    project = root / "tail-project"
    project.mkdir()
    make_project(project)
    try:
        fat.command_to(argparse.Namespace(image=str(image), project=str(project), force=True))
    except ValueError as exc:
        require("non-zero data" in str(exc), "wrong unknown-tail protection error")
    else:
        raise AssertionError("non-zero unknown partition tail was treated as blank")

    # An existing non-FAT32 MBR partition must never be replaced implicitly.
    image = root / "unknown-partition.img"
    image.write_bytes(bytes(64 * 1024 * 1024))
    mbr = bytearray(512)
    mbr[446 + 4] = 0x83
    mbr[446 + 8:446 + 12] = (fat.PARTITION_START).to_bytes(4, "little")
    mbr[446 + 12:446 + 16] = (100000).to_bytes(4, "little")
    mbr[510:512] = b"\x55\xaa"
    with image.open("r+b") as f:
        f.write(mbr)
    try:
        fat.command_to(argparse.Namespace(image=str(image), project=str(project), force=True))
    except ValueError as exc:
        require("partition entry" in str(exc), "wrong unknown partition-table protection error")
    else:
        raise AssertionError("non-FAT32 MBR partition was overwritten")


def test_corrupt_fails_closed(root: Path) -> None:
    image = root / "corrupt.img"
    image.write_bytes(bytes(64 * 1024 * 1024))
    data = bytearray(image.read_bytes())
    data[fat.PARTITION_START * fat.SECTOR:fat.PARTITION_START * fat.SECTOR + 4] = b"BAD!"
    image.write_bytes(data)
    try:
        fat._load_any_volume(image)
    except ValueError:
        return
    raise AssertionError("corrupt unknown filesystem was accepted as an empty disk")



def test_mbedtls_host_sources_are_not_synced() -> None:
    require(fat.should_skip(Path("external/src/mbedtls/4.1.2/library/ssl_tls.c")),
            "Mbed TLS host source checkout must not be copied into the 64 MiB guest image")
    require(not fat.should_skip(Path("external/include/mbedtls/ssl.h")),
            "staged Mbed TLS headers must be copied into the guest")
    require(not fat.should_skip(Path("external/include/psa/crypto.h")),
            "staged PSA headers must be copied into the guest")
    require(not fat.should_skip(Path("external/lib/i386/libmbedtls.a")),
            "prebuilt i386 TLS archives must be copied into the guest")
    require(not fat.should_skip(Path("external/certs/cacert.pem")),
            "CA trust bundle must be copied into the guest")


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="ipsos-fat32-test-") as temp_name:
        root = Path(temp_name)
        test_fresh_volume(root)
        test_v2_migration(root)
        test_v3_migration(root)
        test_unknown_blank_volume_fails_closed(root)
        test_corrupt_fails_closed(root)
        test_mbedtls_host_sources_are_not_synced()
    print("FAT32 SYNC TESTS PASSED: format/geometry/MBR/FSInfo, read/write round-trip, UTF-8 LFN, binary files, IPSFS v2/v3 migration, backups, conflict guard, safe sync-from, unknown-volume and corrupt-volume refusal, Mbed TLS host-source exclusion")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
