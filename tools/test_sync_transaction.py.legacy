#!/usr/bin/env python3
"""Transactional IPSFS sync tests: v2 migration, v3 preservation, fail-closed."""
from __future__ import annotations
import argparse
import hashlib
import tempfile
from pathlib import Path
import ipsfs_sync as sync


def require(ok: bool, message: str) -> None:
    if not ok:
        raise RuntimeError(message)


def setbit(buf: bytearray, bit: int) -> None:
    buf[bit // 8] |= 1 << (bit % 8)


def make_v2_image(path: Path) -> None:
    # The legacy v2 volume is 18,432 blocks, but the containing raw image is
    # large enough for a future v3 volume. The extension after v2 is all zero.
    total = 18432
    path.write_bytes(bytes(64 * 1024 * 1024))
    super_area = bytearray(6 * sync.SECTOR)
    inode_bitmap = bytearray(16)
    block_bitmap = bytearray((total + 7) // 8)
    for ino in range(7):
        setbit(inode_bitmap, ino)
    for block in range(139):
        setbit(block_bitmap, block)
    super_area[:16] = __import__('struct').pack('<IIII', sync.V2_MAGIC, 128, total, 1)
    super_area[16:32] = inode_bitmap
    super_area[32:32 + len(block_bitmap)] = block_bitmap

    def write_sector(block: int, data: bytes) -> None:
        with path.open('r+b') as f:
            f.seek((sync.START_LBA + block) * sync.SECTOR)
            f.write(data.ljust(sync.SECTOR, b'\0')[:sync.SECTOR])

    with path.open('r+b') as f:
        f.seek(sync.START_LBA * sync.SECTOR)
        f.write(super_area)

    def inode(typ: int, size: int, first: int) -> bytes:
        raw = bytearray(sync.SECTOR)
        __import__('struct').pack_into('<B3xI126I', raw, 0, typ, size, first, *([0] * 125))
        return bytes(raw)

    # root -> programs -> hello.txt; root -> home -> notes.txt and empty/.
    for ino, raw in (
        (1, inode(2, 512, 134)),
        (2, inode(2, 512, 135)),
        (3, inode(1, 14, 136)),
        (4, inode(2, 512, 137)),
        (5, inode(1, 14, 138)),
        (6, inode(2, 0, 0)),
    ):
        write_sector(6 + ino, raw)

    def dirblock(entries: list[tuple[int, bytes]]) -> bytes:
        raw = bytearray(sync.SECTOR)
        for slot, (ino, name) in enumerate(entries):
            __import__('struct').pack_into('<I28s', raw, slot * 32, ino, name + b'\0')
        return bytes(raw)

    write_sector(134, dirblock([(2, b'programs'), (4, b'home')]))
    write_sector(135, dirblock([(3, b'hello.txt')]))
    write_sector(136, b'old user data\n')
    write_sector(137, dirblock([(5, b'notes.txt'), (6, b'empty')]))
    write_sector(138, b'keep this too\n')


def make_project(root: Path) -> Path:
    project = root / 'project'
    (project / 'src' / 'kernel').mkdir(parents=True)
    (project / 'Buildfile').write_text(
        'CC src/kernel/kernel.c\nH src/kernel/kernel.h\n', encoding='utf-8')
    (project / 'src/kernel/kernel.c').write_text('void kernel(void) {}\n', encoding='utf-8')
    (project / 'src/kernel/kernel.h').write_text('#define KERNEL 1\n', encoding='utf-8')
    return project


def digest(path: Path) -> str:
    return hashlib.sha256(path.read_bytes()).hexdigest()


def main() -> int:
    with tempfile.TemporaryDirectory(prefix='ipsos-sync-tx-') as td:
        root = Path(td)
        project = make_project(root)

        # Legacy v2 is migrated once, preserving every reachable file and
        # directory; the v2->v3 candidate is verified before commit.
        v2 = root / 'legacy.img'
        make_v2_image(v2)
        files, dirs = sync.load_volume(v2)
        require(files.get('/programs/hello.txt') == b'old user data\n', 'v2 user file was not parsed')
        require(files.get('/home/notes.txt') == b'keep this too\n', 'second v2 user file was not parsed')
        require('/home/empty' in dirs, 'v2 empty directory was not parsed')
        before_v2 = v2.read_bytes()
        v2_args = argparse.Namespace(image=str(v2), project=str(project), force=True)
        sync.command_to(v2_args)
        migrated_files, migrated_dirs = sync.load_volume(v2)
        require(migrated_files.get('/programs/hello.txt') == b'old user data\n', 'migration lost /programs/hello.txt')
        require(migrated_files.get('/home/notes.txt') == b'keep this too\n', 'migration lost /home/notes.txt')
        require('/home/empty' in migrated_dirs, 'migration lost an empty user directory')
        require('/src' in migrated_dirs and '/src/IPSOS' in migrated_dirs, 'migration did not create /src/IPSOS')
        require(migrated_files.get('/src/IPSOS/src/kernel/kernel.c') == b'void kernel(void) {}\n', 'migration did not install host source')
        with v2.open('rb') as f:
            migrated_magic = sync.read_block(f, 0)[:4]
        require(migrated_magic == __import__('struct').pack('<I', sync.V3_MAGIC), 'v2 image was not upgraded to v3')
        migrated_image = v2.read_bytes()
        changed = [i for i in range(len(before_v2) // sync.SECTOR)
                   if before_v2[i*sync.SECTOR:(i+1)*sync.SECTOR] != migrated_image[i*sync.SECTOR:(i+1)*sync.SECTOR]]
        require(all(sync.START_LBA <= sec < sync.START_LBA + sync.V3_BLOCKS for sec in changed),
                'v2 migration modified sectors outside IPSFS')
        backups = list((root / '.ipsos-sync-backups').glob('legacy.img.*.bak'))
        require(backups, 'v2 migration did not create a verified backup')
        require(sync.command_check(v2_args) == 0, 'sync-check failed after v2 migration')
        migrated_stable = v2.read_bytes()
        sync.command_to(v2_args)
        require(v2.read_bytes() == migrated_stable, 'second sync after v2 migration was not a no-op')

        # A non-zero extension beyond the v2 filesystem is unknown data and
        # must block migration before the original image changes.
        unsafe_v2 = root / 'legacy-with-tail.img'
        make_v2_image(unsafe_v2)
        with unsafe_v2.open('r+b') as f:
            f.seek((sync.START_LBA + 20000) * sync.SECTOR)
            f.write(b'keep outside v2')
        before_unsafe = digest(unsafe_v2)
        try:
            sync.command_to(argparse.Namespace(image=str(unsafe_v2), project=str(project), force=True))
        except ValueError as exc:
            require('non-zero data after the legacy IPSFS extent' in str(exc), f'unexpected extension error: {exc}')
        else:
            raise RuntimeError('migration overwrote non-zero data after the v2 volume')
        require(digest(unsafe_v2) == before_unsafe, 'unsafe v2 migration changed original image')

        # Corrupt/unreachable allocated inode: refuse before touching source image.
        bad = root / 'bad.img'
        sync.rebuild_v3(bad, {'/keep.txt': b'keep me'}, {'/keep'})
        # Set allocated inode bit 20 with no directory entry.
        with bad.open('r+b') as f:
            f.seek(sync.START_LBA * sync.SECTOR + 16 + 20 // 8)
            v = f.read(1)[0] | (1 << (20 % 8))
            f.seek(sync.START_LBA * sync.SECTOR + 16 + 20 // 8)
            f.write(bytes([v]))
        before = digest(bad)
        try:
            sync.command_to(argparse.Namespace(image=str(bad), project=str(project), force=True))
        except ValueError as exc:
            require('unreachable allocated inodes' in str(exc), f'unexpected corruption error: {exc}')
        else:
            raise RuntimeError('corrupt filesystem was accepted')
        require(digest(bad) == before, 'failed sync modified the original image')

        # Blank superblock with non-zero payload is not treated as a fresh disk.
        unknown = root / 'unknown.img'
        unknown.write_bytes(bytes((sync.START_LBA + sync.V3_BLOCKS) * sync.SECTOR))
        with unknown.open('r+b') as f:
            f.seek(sync.START_LBA * sync.SECTOR + 8192)
            f.write(b'not blank')
        before = digest(unknown)
        try:
            sync.command_to(argparse.Namespace(image=str(unknown), project=str(project), force=True))
        except ValueError as exc:
            require('volume contains non-zero data' in str(exc), f'unexpected blank-super error: {exc}')
        else:
            raise RuntimeError('unknown non-empty filesystem was accepted')
        require(digest(unknown) == before, 'unknown filesystem was modified')

    print('SYNC TRANSACTION TEST: PASS (v2->v3 migration preserves files/directories, unknown tail refused, backup verified, corrupt v3 fail-closed)')
    return 0


if __name__ == '__main__':
    raise SystemExit(main())
