#!/usr/bin/env python3
"""Transactional host <-> IPSOS FAT32 volume synchronizer.

The image keeps the BIOS loader/kernel in LBAs 0..2047.  A standard FAT32
partition starts at LBA 2048 and extends to the end of the image.  Existing
IPSFS v2/v3 images are read using the strict legacy decoder and migrated into
FAT32 on a private candidate image; the original is backed up before commit.
"""
from __future__ import annotations

import argparse
import datetime as _dt
import hashlib
import os
import shutil
import struct
import sys
import tempfile
from pathlib import Path, PurePosixPath

import ipsfs_sync as legacy

SECTOR = 512
PARTITION_START = 2048
MIN_FAT32_CLUSTERS = 65525
RESERVED_SECTORS = 32
FAT_COPIES = 2
SECTORS_PER_CLUSTER = 1
FAT32_TYPES = {0x0B, 0x0C, 0x1B, 0x1C}
FAT_EOC = 0x0FFFFFFF
FAT_EOC_MIN = 0x0FFFFFF8
FAT_BAD = 0x0FFFFFF7
LFN_ATTR = 0x0F
MAX_LFN_UNITS = 255
MAX_PATH_BYTES = 4096

SKIP_DIRS = legacy.SKIP_DIRS | {".fat32-sync-backups"}
SKIP_SUFFIXES = legacy.SKIP_SUFFIXES | {".legacy"}
SKIP_NAMES = legacy.SKIP_NAMES
TLS_GUEST_ARCHIVES = {"libmbedtls.a", "libmbedx509.a", "libmbedcrypto.a"}
SYSTEM_ROOT_DIRS = {"/apps", "/programs", "/sys", "/usr"}
PROJECT_PREFIX = "/src/IPSOS"
# The full Mbed TLS / TF-PSA source checkout is host-only. The guest receives
# staged headers and prebuilt i386 archives under external/include and external/lib.


def _u16(buf: bytes | bytearray, off: int) -> int:
    return struct.unpack_from("<H", buf, off)[0]


def _u32(buf: bytes | bytearray, off: int) -> int:
    return struct.unpack_from("<I", buf, off)[0]


def _p16(buf: bytearray, off: int, value: int) -> None:
    struct.pack_into("<H", buf, off, value & 0xFFFF)


def _p32(buf: bytearray, off: int, value: int) -> None:
    struct.pack_into("<I", buf, off, value & 0xFFFFFFFF)


def should_skip(rel: Path) -> bool:
    parts = rel.parts
    # Keep only the three prebuilt TLS archives needed by guest TCC. Other
    # static archives and all build artifacts remain host-only.
    if parts[:3] == ("external", "lib", "i386") and rel.name in TLS_GUEST_ARCHIVES:
        return False
    # The complete Mbed TLS/TF-PSA source checkout is host-only. The guest
    # needs only external/include (staged public headers) and external/lib/i386.
    if parts[:3] == ("external", "src", "mbedtls"):
        return True
    if any(part in SKIP_DIRS for part in parts):
        return True
    if rel.name in SKIP_NAMES:
        return True
    if rel.suffix.lower() in SKIP_SUFFIXES:
        # Static archives are normally host build artifacts, but these exact
        # i386 Mbed TLS libraries are inputs to the guest TCC app linker.
        if not (parts[:3] == ("external", "lib", "i386") and rel.suffix.lower() == ".a"):
            return True
    return False


def walk_project(project: Path) -> tuple[dict[str, bytes], set[str]]:
    files: dict[str, bytes] = {}
    dirs: set[str] = {PROJECT_PREFIX}
    for base, dirnames, filenames in os.walk(project):
        base_path = Path(base)
        rel_base = base_path.relative_to(project)
        if rel_base.parts:
            dirs.add(PROJECT_PREFIX + "/" + rel_base.as_posix())
        dirnames[:] = sorted(d for d in dirnames if not should_skip((base_path / d).relative_to(project)))
        for dirname in dirnames:
            rel = (base_path / dirname).relative_to(project)
            dirs.add(PROJECT_PREFIX + "/" + rel.as_posix())
        for filename in sorted(filenames):
            path = base_path / filename
            rel = path.relative_to(project)
            if should_skip(rel) or not path.is_file() or path.name == "tcc":
                continue
            guest = PROJECT_PREFIX + "/" + rel.as_posix()
            files[guest] = path.read_bytes()
    return files, dirs


class Fat32Volume:
    def __init__(self, path: Path, writable: bool = False):
        self.path = path
        self.f = path.open("r+b" if writable else "rb")
        self.writable = writable
        self.image_sectors = path.stat().st_size // SECTOR
        self.partition_start = 0
        self.partition_sectors = 0
        self.reserved = 0
        self.fat_count = 0
        self.fat_sectors = 0
        self.sectors_per_cluster = 0
        self.root_cluster = 0
        self.data_start = 0
        self.cluster_count = 0
        self.max_cluster = 0
        self._fat_cache: dict[int, bytes] = {}
        self._parse()

    def close(self):
        self.f.close()

    def __enter__(self):
        return self

    def __exit__(self, *_exc):
        self.close()

    def read_sector(self, lba: int) -> bytes:
        if lba < 0 or lba >= self.image_sectors:
            raise ValueError(f"sector {lba} is outside the image")
        self.f.seek(lba * SECTOR)
        raw = self.f.read(SECTOR)
        if len(raw) != SECTOR:
            raise ValueError(f"short read at sector {lba}")
        return raw

    def write_sector(self, lba: int, data: bytes) -> None:
        if not self.writable:
            raise ValueError("volume is read-only")
        if len(data) != SECTOR or lba < 0 or lba >= self.image_sectors:
            raise ValueError("invalid sector write")
        self.f.seek(lba * SECTOR)
        self.f.write(data)

    def _parse(self) -> None:
        if self.image_sectors <= PARTITION_START + 32:
            raise ValueError("image is too small for a FAT32 partition")
        mbr = self.read_sector(0)
        if mbr[510:512] != b"\x55\xaa":
            raise ValueError("missing MBR signature")
        partitions = []
        for i in range(4):
            off = 446 + i * 16
            ptype = mbr[off + 4]
            start = _u32(mbr, off + 8)
            count = _u32(mbr, off + 12)
            if ptype in FAT32_TYPES and start and count:
                partitions.append((start, count, ptype))
        if not partitions:
            raise ValueError("no FAT32 partition entry found in MBR")
        self.partition_start, self.partition_sectors, _ = partitions[0]
        if self.partition_start + self.partition_sectors > self.image_sectors:
            raise ValueError("FAT32 partition extends beyond the image")
        boot = self.read_sector(self.partition_start)
        if boot[510:512] != b"\x55\xaa":
            raise ValueError("FAT32 boot-sector signature is missing")
        if _u16(boot, 11) != SECTOR:
            raise ValueError("unsupported FAT32 bytes-per-sector value")
        spc = boot[13]
        if not spc or spc > 128 or spc & (spc - 1):
            raise ValueError("invalid FAT32 sectors-per-cluster")
        reserved, fats = _u16(boot, 14), boot[16]
        fat16_size = _u16(boot, 22)
        total16 = _u16(boot, 19)
        total32 = _u32(boot, 32)
        fatsz32 = _u32(boot, 36)
        if _u16(boot, 17) != 0 or total16 != 0 or fat16_size != 0 or not fatsz32:
            raise ValueError("BPB is not a FAT32 layout")
        if not 1 <= fats <= 2 or reserved < 16:
            raise ValueError("unsupported FAT32 reserved/FAT count")
        total = total32
        if not total or total > self.partition_sectors:
            raise ValueError("invalid FAT32 total-sector count")
        if reserved + fats * fatsz32 >= total:
            raise ValueError("invalid FAT32 data-area offset")
        clusters = (total - reserved - fats * fatsz32) // spc
        if clusters < MIN_FAT32_CLUSTERS:
            raise ValueError(f"volume has only {clusters} clusters; it is not valid FAT32")
        root_cluster = _u32(boot, 44) & 0x0FFFFFFF
        if root_cluster < 2 or root_cluster > clusters + 1:
            raise ValueError("invalid FAT32 root cluster")
        if (clusters + 2) * 4 > fatsz32 * SECTOR:
            raise ValueError("FAT32 table is too small for the data area")
        ext_flags = _u16(boot, 40)
        if ext_flags & 0x80 and (ext_flags & 0x0F) != 0:
            raise ValueError("only the first active FAT copy is supported")
        self.reserved = reserved
        self.fat_count = fats
        self.fat_sectors = fatsz32
        self.sectors_per_cluster = spc
        self.root_cluster = root_cluster
        self.data_start = self.partition_start + reserved + fats * fatsz32
        self.cluster_count = clusters
        self.max_cluster = clusters + 1

    def fat_get(self, cluster: int) -> int:
        if cluster < 0 or cluster > self.max_cluster:
            raise ValueError(f"FAT cluster {cluster} is out of range")
        byte_off = cluster * 4
        sector_index, in_sector = divmod(byte_off, SECTOR)
        if sector_index >= self.fat_sectors:
            raise ValueError("FAT entry points outside FAT table")
        raw = self._fat_cache.get(sector_index)
        if raw is None:
            raw = self.read_sector(self.partition_start + self.reserved + sector_index)
            self._fat_cache[sector_index] = raw
        return _u32(raw, in_sector) & 0x0FFFFFFF

    def cluster_lba(self, cluster: int) -> int:
        if cluster < 2 or cluster > self.max_cluster:
            raise ValueError(f"invalid data cluster {cluster}")
        return self.data_start + (cluster - 2) * self.sectors_per_cluster

    def chain(self, start: int) -> list[int]:
        if start == 0:
            return []
        current = start
        seen: set[int] = set()
        chain: list[int] = []
        while True:
            if current < 2 or current > self.max_cluster:
                raise ValueError(f"cluster chain points outside data area: {current}")
            if current in seen:
                raise ValueError(f"cluster-chain loop at cluster {current}")
            seen.add(current)
            chain.append(current)
            if len(chain) > self.cluster_count:
                raise ValueError("cluster chain exceeds volume cluster count")
            nxt = self.fat_get(current)
            if nxt >= FAT_EOC_MIN:
                return chain
            if nxt == 0 or nxt == FAT_BAD or nxt == 1:
                raise ValueError(f"invalid FAT link {nxt:#x} from cluster {current}")
            current = nxt

    def read_cluster(self, cluster: int) -> bytes:
        base = self.cluster_lba(cluster)
        return b"".join(self.read_sector(base + i) for i in range(self.sectors_per_cluster))

    @staticmethod
    def _short_name(raw: bytes) -> str:
        name = bytearray(raw[:8])
        ext = bytearray(raw[8:11])
        if name and name[0] == 0x05:
            name[0] = 0xE5
        base = bytes(name).decode("cp437", "replace").rstrip(" ")
        suffix = bytes(ext).decode("cp437", "replace").rstrip(" ")
        nt = raw[12]
        if nt & 0x08:
            base = base.lower()
        if nt & 0x10:
            suffix = suffix.lower()
        return base + (("." + suffix) if suffix else "")

    @staticmethod
    def _lfn_piece(raw: bytes) -> list[int]:
        offsets = (1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30)
        return [_u16(raw, off) for off in offsets]

    @staticmethod
    def _decode_lfn(units: list[int]) -> str | None:
        cleaned: list[int] = []
        for unit in units:
            if unit == 0:
                break
            if unit == 0xFFFF:
                break
            cleaned.append(unit)
        if not cleaned:
            return None
        try:
            return bytes().join(struct.pack("<H", u) for u in cleaned).decode("utf-16le", "strict")
        except UnicodeDecodeError:
            return None

    @staticmethod
    def _lfn_checksum(short: bytes) -> int:
        checksum = 0
        for byte in short[:11]:
            checksum = (((checksum & 1) << 7) + (checksum >> 1) + byte) & 0xFF
        return checksum

    def iter_directory(self, start_cluster: int):
        lfn_units = [0xFFFF] * (20 * 13)
        lfn_expected = 0
        lfn_checksum = None
        lfn_valid = False
        lfn_count = 0
        for cluster in self.chain(start_cluster):
            raw_cluster = self.read_cluster(cluster)
            for off in range(0, len(raw_cluster), 32):
                raw = raw_cluster[off:off + 32]
                first, attr = raw[0], raw[11]
                if first == 0:
                    return
                if first == 0xE5:
                    lfn_valid = False
                    lfn_count = 0
                    lfn_expected = 0
                    continue
                if attr == LFN_ATTR:
                    ordinal = first & 0x1F
                    if first & 0x40:
                        lfn_units = [0xFFFF] * (20 * 13)
                        lfn_expected = ordinal
                        lfn_checksum = raw[13]
                        lfn_valid = 1 <= ordinal <= 20
                        lfn_count = 0
                    if (not lfn_valid or ordinal != lfn_expected or raw[12] != 0 or
                            _u16(raw, 26) != 0 or raw[13] != lfn_checksum):
                        lfn_valid = False
                        lfn_count = 0
                        lfn_expected = 0
                        continue
                    base = (ordinal - 1) * 13
                    lfn_units[base:base + 13] = self._lfn_piece(raw)
                    lfn_expected -= 1
                    lfn_count += 1
                    continue
                if attr & 0x08:
                    lfn_valid = False
                    lfn_count = 0
                    lfn_expected = 0
                    continue
                short = raw[:11]
                long_name = None
                if (lfn_valid and lfn_expected == 0 and
                        self._lfn_checksum(short) == lfn_checksum):
                    long_name = self._decode_lfn(lfn_units)
                name = long_name or self._short_name(raw)
                if not name or name in (".", ".."):
                    continue
                first_cluster = ((_u16(raw, 20) << 16) | _u16(raw, 26)) & 0x0FFFFFFF
                yield name, attr, first_cluster, _u32(raw, 28)
                lfn_valid = False
                lfn_count = 0
                lfn_expected = 0

    def read_tree(self) -> tuple[dict[str, bytes], set[str]]:
        files: dict[str, bytes] = {}
        dirs: set[str] = {"/"}
        seen_dirs: set[int] = set()
        seen_file_clusters: dict[int, str] = {}

        def walk(path: str, cluster: int) -> None:
            if cluster in seen_dirs:
                raise ValueError(f"directory cluster {cluster} is referenced more than once ({path})")
            seen_dirs.add(cluster)
            dirs.add(path)
            for name, attr, first_cluster, size in self.iter_directory(cluster):
                if "/" in name or name in ("", ".", ".."):
                    raise ValueError(f"invalid FAT32 name in {path}: {name!r}")
                child = (path.rstrip("/") + "/" + name) if path != "/" else "/" + name
                if attr & 0x10:
                    if first_cluster < 2:
                        raise ValueError(f"directory {child} has no valid first cluster")
                    walk(child, first_cluster)
                else:
                    if size == 0:
                        files[child] = b""
                        continue
                    if first_cluster < 2:
                        raise ValueError(f"file {child} has size {size} but no data cluster")
                    data = bytearray()
                    for c in self.chain(first_cluster):
                        owner = seen_file_clusters.get(c)
                        if owner and owner != child:
                            raise ValueError(f"cross-linked FAT32 cluster {c}: {owner} and {child}")
                        seen_file_clusters[c] = child
                        data += self.read_cluster(c)
                        if len(data) >= size:
                            break
                    if len(data) < size:
                        raise ValueError(f"file {child} chain is shorter than its size")
                    files[child] = bytes(data[:size])

        walk("/", self.root_cluster)
        return files, dirs


def _utf16_units(name: str) -> list[int]:
    if not name or name in (".", "..") or "/" in name or "\\" in name:
        raise ValueError(f"invalid FAT32 path component: {name!r}")
    if name.endswith((" ", ".")) or any(ord(c) < 0x20 or c in ':*?"<>|' for c in name):
        raise ValueError(f"FAT32 forbids characters in filename: {name!r}")
    encoded = name.encode("utf-16le", "strict")
    units = list(struct.unpack("<" + "H" * (len(encoded) // 2), encoded))
    if len(units) > MAX_LFN_UNITS or len(name.encode("utf-8")) > 255:
        raise ValueError(f"FAT32 filename exceeds the kernel UTF-8/UTF-16 name limit: {name!r}")
    return units


def _checksum(short: bytes) -> int:
    value = 0
    for byte in short[:11]:
        value = (((value & 1) << 7) + (value >> 1) + byte) & 0xFF
    return value


def _make_alias(name: str, used: set[bytes]) -> bytes:
    base, dot, ext = name.rpartition(".")
    if not dot:
        base, ext = name, ""
    def clean(s: str) -> str:
        out = []
        for ch in s.upper():
            if ch.isascii() and (ch.isalnum() or ch in "_$~-!#%&'()@^`{}"):
                out.append(ch)
        return "".join(out)
    clean_base = clean(base) or "FILE"
    clean_ext = clean(ext)[:3]
    for n in range(1, 1_000_000):
        suffix = f"~{n}"
        prefix = clean_base[:max(1, 8 - len(suffix))]
        raw = (prefix + suffix).ljust(8)[:8] + clean_ext.ljust(3)[:3]
        candidate = raw.encode("ascii")
        if candidate not in used:
            used.add(candidate)
            return candidate
    raise ValueError(f"cannot produce a unique FAT short-name alias for {name!r}")


def _lfn_records(name: str, short: bytes) -> list[bytes]:
    units = _utf16_units(name)
    count = (len(units) + 12) // 13
    check = _checksum(short)
    records: list[bytes] = []
    offsets = (1, 3, 5, 7, 9, 14, 16, 18, 20, 22, 24, 28, 30)
    for ordinal in range(count, 0, -1):
        entry = bytearray(32)
        entry[0] = ordinal | (0x40 if ordinal == count else 0)
        entry[11] = LFN_ATTR
        entry[12] = 0
        entry[13] = check
        _p16(entry, 26, 0)
        for i, off in enumerate(offsets):
            pos = (ordinal - 1) * 13 + i
            value = units[pos] if pos < len(units) else (0 if pos == len(units) else 0xFFFF)
            _p16(entry, off, value)
        records.append(bytes(entry))
    return records


def _short_entry(alias: bytes, attr: int, first_cluster: int, size: int) -> bytes:
    entry = bytearray(32)
    entry[:11] = alias
    entry[11] = attr
    # Stable valid FAT timestamps: 2026-01-01 00:00:00.
    _p16(entry, 14, 0)
    _p16(entry, 16, 0x5C21)
    _p16(entry, 18, 0x5C21)
    _p16(entry, 20, (first_cluster >> 16) & 0xFFFF)
    _p16(entry, 22, 0)
    _p16(entry, 24, 0x5C21)
    _p16(entry, 26, first_cluster & 0xFFFF)
    _p32(entry, 28, size)
    return bytes(entry)


def _dot_entry(name: bytes, cluster: int) -> bytes:
    entry = bytearray(32)
    entry[:11] = name.ljust(11, b" ")
    entry[11] = 0x10
    _p16(entry, 16, 0x5C21)
    _p16(entry, 18, 0x5C21)
    _p16(entry, 20, (cluster >> 16) & 0xFFFF)
    _p16(entry, 24, 0x5C21)
    _p16(entry, 26, cluster & 0xFFFF)
    return bytes(entry)


def _geometry(total_sectors: int) -> tuple[int, int]:
    fat_sectors = 1
    for _ in range(100):
        clusters = (total_sectors - RESERVED_SECTORS - FAT_COPIES * fat_sectors) // SECTORS_PER_CLUSTER
        needed = ((clusters + 2) * 4 + SECTOR - 1) // SECTOR
        if needed == fat_sectors:
            break
        fat_sectors = needed
    clusters = (total_sectors - RESERVED_SECTORS - FAT_COPIES * fat_sectors) // SECTORS_PER_CLUSTER
    if clusters < MIN_FAT32_CLUSTERS:
        raise ValueError(
            f"image yields only {clusters} data clusters; FAT32 requires at least {MIN_FAT32_CLUSTERS}. "
            "Use a larger image (at least about 34 MiB total)."
        )
    if (clusters + 2) * 4 > fat_sectors * SECTOR:
        raise ValueError("calculated FAT is too small")
    return fat_sectors, clusters


def _make_boot_sector(partition_start: int, total_sectors: int, fat_sectors: int) -> bytes:
    boot = bytearray(SECTOR)
    boot[0:3] = b"\xEB\x58\x90"
    boot[3:11] = b"IPSOS   "
    _p16(boot, 11, SECTOR)
    boot[13] = SECTORS_PER_CLUSTER
    _p16(boot, 14, RESERVED_SECTORS)
    boot[16] = FAT_COPIES
    _p16(boot, 17, 0)
    _p16(boot, 19, 0)
    boot[21] = 0xF8
    _p16(boot, 22, 0)
    _p16(boot, 24, 63)
    _p16(boot, 26, 255)
    _p32(boot, 28, partition_start)
    _p32(boot, 32, total_sectors)
    _p32(boot, 36, fat_sectors)
    _p16(boot, 40, 0)
    _p16(boot, 42, 0)
    _p32(boot, 44, 2)
    _p16(boot, 48, 1)
    _p16(boot, 50, 6)
    boot[64] = 0x80
    boot[66] = 0x29
    _p32(boot, 67, 0x4950534F)
    boot[71:82] = b"IPSOS FAT32"
    boot[82:90] = b"FAT32   "
    boot[510:512] = b"\x55\xAA"
    return bytes(boot)


def _make_fsinfo(free_clusters: int, next_free: int) -> bytes:
    fsinfo = bytearray(SECTOR)
    _p32(fsinfo, 0, 0x41615252)
    _p32(fsinfo, 484, 0x61417272)
    _p32(fsinfo, 488, free_clusters)
    _p32(fsinfo, 492, next_free)
    _p32(fsinfo, 508, 0xAA550000)
    return bytes(fsinfo)


def build_fat32_image(image: Path, files: dict[str, bytes], directories: set[str]) -> None:
    """Rebuild only the FAT32 partition in an already-copied candidate image."""
    image_sectors = image.stat().st_size // SECTOR
    if image.stat().st_size % SECTOR:
        raise ValueError("image size is not a whole number of sectors")
    total_sectors = image_sectors - PARTITION_START
    if total_sectors <= RESERVED_SECTORS + 2:
        raise ValueError("image is too small for a partition")
    fat_sectors, cluster_count = _geometry(total_sectors)
    max_cluster = cluster_count + 1
    data_start_rel = RESERVED_SECTORS + FAT_COPIES * fat_sectors
    cluster_bytes = SECTORS_PER_CLUSTER * SECTOR

    dirs = {"/"} | set(directories) | set(SYSTEM_ROOT_DIRS)
    for path in list(files):
        p = PurePosixPath(path)
        if not path.startswith("/") or ".." in p.parts:
            raise ValueError(f"invalid absolute guest path: {path!r}")
        for i in range(1, len(p.parts) - 1):
            dirs.add("/" + "/".join(p.parts[1:i + 1]))
    for path in list(dirs):
        if path != "/":
            p = PurePosixPath(path)
            if not path.startswith("/") or ".." in p.parts or path.endswith("/"):
                raise ValueError(f"invalid guest directory path: {path!r}")
    collisions = set(files) & dirs
    if collisions:
        raise ValueError("file/directory path collision: " + ", ".join(sorted(collisions)[:5]))

    # Assign one initial cluster per directory (root is cluster 2).  Files get
    # contiguous cluster chains afterwards. Directory chains may grow below.
    dirs_sorted = sorted((d for d in dirs if d != "/"), key=lambda x: (x.count("/"), x.casefold()))
    dir_cluster: dict[str, int] = {"/": 2}
    next_cluster = 3
    for path in dirs_sorted:
        dir_cluster[path] = next_cluster
        next_cluster += 1

    file_cluster: dict[str, list[int]] = {}
    for path in sorted(files, key=lambda x: x.casefold()):
        data = files[path]
        count = (len(data) + cluster_bytes - 1) // cluster_bytes
        if count:
            if next_cluster + count - 1 > max_cluster:
                raise ValueError("FAT32 volume is out of free clusters while allocating file data")
            chain = list(range(next_cluster, next_cluster + count))
            next_cluster += count
        else:
            chain = []
        file_cluster[path] = chain

    # Allocate directory cluster extensions after file chains are placed.  The
    # simple layout is dense, and each extension is represented in the FAT.
    dir_records: dict[str, list[bytes]] = {}
    for d in dirs_sorted:
        records: list[bytes] = []
        parent = str(PurePosixPath(d).parent)
        if parent == ".":
            parent = "/"
        records.extend([_dot_entry(b".", dir_cluster[d]), _dot_entry(b"..", dir_cluster[parent])])
        children: list[tuple[str, bool, bytes | None]] = []
        for child_dir in dirs:
            if child_dir == "/" or str(PurePosixPath(child_dir).parent) != d:
                continue
            children.append((PurePosixPath(child_dir).name, True, None))
        for path, data in files.items():
            if str(PurePosixPath(path).parent) == d:
                children.append((PurePosixPath(path).name, False, data))
        used_aliases: set[bytes] = set()
        # Reserve aliases for entries in this directory before producing LFN.
        for name, is_dir, data in sorted(children, key=lambda x: x[0].casefold()):
            alias = _make_alias(name, used_aliases)
            first = dir_cluster[str(PurePosixPath(d) / name)] if is_dir else (file_cluster[str(PurePosixPath(d) / name)][0] if file_cluster[str(PurePosixPath(d) / name)] else 0)
            size = 0 if is_dir else len(data or b"")
            records.extend(_lfn_records(name, alias))
            records.append(_short_entry(alias, 0x10 if is_dir else 0x20, first, size))
        dir_records[d] = records

    # Root directory records are generated similarly but root has no dot entries.
    root_records: list[bytes] = []
    root_children: list[tuple[str, bool, bytes | None]] = []
    for child_dir in dirs:
        if child_dir != "/" and str(PurePosixPath(child_dir).parent) == "/":
            root_children.append((PurePosixPath(child_dir).name, True, None))
    for path, data in files.items():
        if str(PurePosixPath(path).parent) == "/":
            root_children.append((PurePosixPath(path).name, False, data))
    root_aliases: set[bytes] = set()
    for name, is_dir, data in sorted(root_children, key=lambda x: x[0].casefold()):
        alias = _make_alias(name, root_aliases)
        full = "/" + name
        first = dir_cluster[full] if is_dir else (file_cluster[full][0] if file_cluster[full] else 0)
        size = 0 if is_dir else len(data or b"")
        root_records.extend(_lfn_records(name, alias))
        root_records.append(_short_entry(alias, 0x10 if is_dir else 0x20, first, size))

    # Determine directory cluster chains. The first cluster was assigned above;
    # append additional clusters when the entry count exceeds one cluster.
    dir_chain: dict[str, list[int]] = {"/": [2]}
    for d in dirs_sorted:
        needed = max(1, (len(dir_records[d]) * 32 + cluster_bytes - 1) // cluster_bytes)
        chain = [dir_cluster[d]]
        while len(chain) < needed:
            if next_cluster > max_cluster:
                raise ValueError("FAT32 volume is out of free clusters while extending directories")
            chain.append(next_cluster)
            next_cluster += 1
        dir_chain[d] = chain
    root_needed = max(1, (len(root_records) * 32 + cluster_bytes - 1) // cluster_bytes)
    while len(dir_chain["/"]) < root_needed:
        if next_cluster > max_cluster:
            raise ValueError("FAT32 volume is out of free clusters while extending root directory")
        dir_chain["/"].append(next_cluster)
        next_cluster += 1

    if next_cluster - 2 > cluster_count:
        raise ValueError("FAT32 allocation exceeded data-cluster count")

    fat = bytearray(fat_sectors * SECTOR)
    _p32(fat, 0, 0x0FFFFFF8)
    _p32(fat, 4, 0xFFFFFFFF)
    def link_chain(chain: list[int]) -> None:
        for i, cluster in enumerate(chain):
            _p32(fat, cluster * 4, chain[i + 1] if i + 1 < len(chain) else FAT_EOC)
    for chain in dir_chain.values():
        link_chain(chain)
    for chain in file_cluster.values():
        link_chain(chain)

    mbr = bytearray(SECTOR)
    # Preserve the BIOS boot-code area and its partition table slots. This is
    # overwritten by host_build.stage_image only in the first 446 bytes.
    with image.open("r+b") as f:
        f.seek(0)
        old_mbr = f.read(SECTOR)
        if len(old_mbr) == SECTOR:
            mbr[:446] = old_mbr[:446]
        # This partition consumes the entire region from LBA 2048 to EOF,
        # so stale entries 2..4 must not survive and overlap it.
        mbr[446:510] = bytes(64)
        mbr[446] = 0x00
        mbr[450] = 0x0C
        mbr[447:450] = b"\xFE\xFF\xFF"
        mbr[451:454] = b"\xFF\xFF\xFF"
        _p32(mbr, 454, PARTITION_START)
        _p32(mbr, 458, total_sectors)
        mbr[510:512] = b"\x55\xAA"
        f.seek(0)
        f.write(mbr)

        boot = _make_boot_sector(PARTITION_START, total_sectors, fat_sectors)
        # The kernel does not update FSInfo after every allocation, so leave
        # both advisory counters unknown rather than publishing stale values.
        fsinfo = _make_fsinfo(0xFFFFFFFF, 0xFFFFFFFF)
        def write_lba(lba: int, raw: bytes) -> None:
            f.seek(lba * SECTOR)
            f.write(raw)
        write_lba(PARTITION_START, boot)
        write_lba(PARTITION_START + 1, fsinfo)
        write_lba(PARTITION_START + 6, boot)
        write_lba(PARTITION_START + 7, fsinfo)
        # Write FAT copies.
        fat_lba = PARTITION_START + RESERVED_SECTORS
        f.seek(fat_lba * SECTOR)
        f.write(fat)
        f.seek((fat_lba + fat_sectors) * SECTOR)
        f.write(fat)

        data_lba = PARTITION_START + data_start_rel
        # Store file contents in their allocated cluster chains.
        for path, data in files.items():
            chain = file_cluster[path]
            for i, cluster in enumerate(chain):
                chunk = data[i * cluster_bytes:(i + 1) * cluster_bytes].ljust(cluster_bytes, b"\0")
                lba = data_lba + (cluster - 2) * SECTORS_PER_CLUSTER
                write_lba(lba, chunk)
        # Store directories and their entry arrays, including a zero end marker.
        all_records: dict[str, list[bytes]] = {"/": root_records, **dir_records}
        for path, chain in dir_chain.items():
            records = all_records[path]
            blob = b"".join(records)
            for i, cluster in enumerate(chain):
                chunk = blob[i * cluster_bytes:(i + 1) * cluster_bytes].ljust(cluster_bytes, b"\0")
                lba = data_lba + (cluster - 2) * SECTORS_PER_CLUSTER
                write_lba(lba, chunk)
        f.flush()
        os.fsync(f.fileno())


def _valid_fat32(image: Path) -> bool:
    try:
        with Fat32Volume(image) as volume:
            return volume.cluster_count >= MIN_FAT32_CLUSTERS
    except (OSError, ValueError, struct.error):
        return False


def _load_any_volume(image: Path) -> tuple[dict[str, bytes], set[str], str]:
    if _valid_fat32(image):
        with Fat32Volume(image) as volume:
            files, dirs = volume.read_tree()
        return files, dirs, "FAT32"
    # Legacy IPSFS parser is deliberately strict and fail-closed.
    files, dirs = legacy.load_volume(image)
    if image.stat().st_size >= (PARTITION_START + 10) * SECTOR:
        with image.open("rb") as f:
            f.seek(PARTITION_START * SECTOR)
            magic = f.read(4)
        if magic == struct.pack("<I", legacy.V2_MAGIC):
            return files, dirs, "IPSFS v2"
        if magic == struct.pack("<I", legacy.V3_MAGIC):
            return files, dirs, "IPSFS v3"
        if magic == b"\0\0\0\0":
            return files, dirs, "blank"
    raise ValueError("image is neither a supported FAT32 nor a recognized IPSFS v2/v3 volume")


def _mbr_partition_entries(image: Path) -> list[tuple[int, int, int, int]]:
    with image.open("rb") as f:
        mbr = f.read(SECTOR)
    if len(mbr) != SECTOR or mbr[510:512] != b"\x55\xaa":
        return []
    entries = []
    for i in range(4):
        off = 446 + i * 16
        ptype = mbr[off + 4]
        start = _u32(mbr, off + 8)
        count = _u32(mbr, off + 12)
        if ptype or start or count:
            entries.append((i, ptype, start, count))
    return entries


def _validate_supported_layout(image: Path, kind: str) -> None:
    """The formatter owns one whole-disk FAT32 partition beginning at LBA 2048."""
    entries = _mbr_partition_entries(image)
    if kind == "FAT32":
        with Fat32Volume(image) as volume:
            expected_sectors = image.stat().st_size // SECTOR - PARTITION_START
            if (volume.partition_start != PARTITION_START or
                    volume.partition_sectors != expected_sectors):
                raise ValueError(
                    "FAT32 volume does not use the IPSOS layout (single partition from LBA 2048 to EOF); "
                    "refusing to rebuild a disk with a different partition geometry"
                )
        if len(entries) != 1 or entries[0][0] != 0 or entries[0][2] != PARTITION_START or entries[0][3] != expected_sectors:
            raise ValueError("additional or conflicting MBR partitions found; refusing to overwrite them")
    elif kind in ("IPSFS v2", "IPSFS v3") and entries:
        raise ValueError(
            "legacy IPSFS image also has an MBR partition table; its ownership is ambiguous, "
            "so automatic FAT32 migration is refused"
        )


def _validate_project_tree(files: dict[str, bytes], dirs: set[str]) -> None:
    for path in list(files) + list(dirs):
        if not path.startswith("/") or "//" in path or ".." in PurePosixPath(path).parts:
            raise ValueError(f"invalid guest path: {path!r}")
        if len(path.encode("utf-8")) > 255:
            raise ValueError(f"full guest path exceeds the kernel API limit (255 UTF-8 bytes): {path!r}")
        for component in PurePosixPath(path).parts[1:]:
            _utf16_units(component)
    collisions = set(files) & set(dirs)
    if collisions:
        raise ValueError("file/directory path collision: " + ", ".join(sorted(collisions)[:5]))
    sibling_names: dict[tuple[str, str], str] = {}
    for path in sorted((set(files) | set(dirs)) - {"/"}):
        parent, name = path.rsplit("/", 1)
        key = (parent.casefold(), name.casefold())
        previous = sibling_names.get(key)
        if previous is not None and previous != path:
            raise ValueError(f"FAT32 cannot store case-colliding paths: {previous!r} and {path!r}")
        sibling_names[key] = path


def _copy_image_to_temp(image: Path, temp: Path) -> None:
    shutil.copy2(image, temp)


def _sha256_file(path: Path) -> bytes:
    digest = hashlib.sha256()
    with path.open("rb") as f:
        while chunk := f.read(1024 * 1024):
            digest.update(chunk)
    return digest.digest()


def _commit_candidate(image: Path, candidate: Path) -> tuple[Path | None, int]:
    changed = 0
    with image.open("rb") as old, candidate.open("rb") as new:
        while True:
            a = old.read(SECTOR * 256)
            b = new.read(SECTOR * 256)
            if not a and not b:
                break
            if len(a) != len(b):
                changed += max(len(a), len(b)) // SECTOR
                continue
            changed += sum(1 for i in range(0, len(a), SECTOR) if a[i:i + SECTOR] != b[i:i + SECTOR])
    if changed == 0:
        return None, 0
    stamp = _dt.datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    backup_dir = image.parent / ".fat32-sync-backups"
    backup_dir.mkdir(parents=True, exist_ok=True)
    backup = backup_dir / f"{image.name}.{stamp}.bak"
    shutil.copy2(image, backup)
    # Verify backup before replacing the original.
    if _sha256_file(image) != _sha256_file(backup):
        backup.unlink(missing_ok=True)
        raise ValueError("backup verification failed; original image was not modified")
    os.replace(candidate, image)
    return backup, changed


def _host_source_subset(files: dict[str, bytes]) -> dict[str, bytes]:
    prefix = PROJECT_PREFIX + "/"
    return {p[len(prefix):]: data for p, data in files.items() if p.startswith(prefix)}


def _guest_source_subset(files: dict[str, bytes]) -> dict[str, bytes]:
    return _host_source_subset(files)


def _check_legacy_tail(image: Path, kind: str) -> None:
    """Refuse to destroy unexplained non-zero raw data outside old IPSFS area."""
    if kind not in ("IPSFS v2", "IPSFS v3"):
        return
    with image.open("rb") as f:
        f.seek(PARTITION_START * SECTOR)
        header = f.read(16)
        magic, _inodes, blocks, _root = struct.unpack("<IIII", header)
        legacy_end = (PARTITION_START + blocks) * SECTOR
        f.seek(legacy_end)
        tail = f.read()
        if any(tail):
            raise ValueError(
                "non-zero data exists beyond the recognized legacy IPSFS extent; "
                "refusing FAT32 migration because its ownership is unknown"
            )


def _check_blank_partition(image: Path) -> None:
    """Only initialize a truly unused post-boot area with FAT32."""
    with image.open("rb") as f:
        f.seek(0)
        mbr = f.read(SECTOR)
        if len(mbr) == SECTOR and mbr[510:512] == b"\x55\xaa":
            for i in range(4):
                off = 446 + i * 16
                ptype = mbr[off + 4]
                start = _u32(mbr, off + 8)
                count = _u32(mbr, off + 12)
                if ptype or start or count:
                    raise ValueError(
                        "IPSFS superblock is blank but the MBR already contains a partition entry; "
                        "refusing to overwrite an unrecognized partition table"
                    )
        f.seek(PARTITION_START * SECTOR)
        while chunk := f.read(1024 * 1024):
            if any(chunk):
                raise ValueError(
                    "filesystem metadata is blank but the partition area contains non-zero data; "
                    "refusing to format an unknown volume"
                )


def command_to(args) -> int:
    image = Path(args.image).resolve()
    project = Path(args.project).resolve()
    if not image.is_file():
        raise ValueError(f"image does not exist: {image}; create/extend it first")
    if image.stat().st_size < 40 * 1024 * 1024:
        raise ValueError("FAT32 requires an image of at least 40 MiB; current image is too small")
    old_files, old_dirs, old_kind = _load_any_volume(image)
    _validate_supported_layout(image, old_kind)
    _check_legacy_tail(image, old_kind)
    if old_kind == "blank":
        _check_blank_partition(image)
    host_files, host_dirs = walk_project(project)
    _validate_project_tree(host_files, host_dirs)
    old_project = _guest_source_subset(old_files)
    new_project = _host_source_subset(host_files)
    diffs = sorted(p for p in set(old_project) | set(new_project) if old_project.get(p) != new_project.get(p))
    if old_project and diffs and not args.force:
        sample = ", ".join(diffs[:8])
        raise ValueError(
            f"host and guest source trees differ ({len(diffs)} files): {sample}. "
            "Run 'make sync-from-image' to import guest changes or use SYNC_FORCE=1 to overwrite guest sources."
        )

    merged_files = {p: d for p, d in old_files.items()
                    if not (p == PROJECT_PREFIX or p.startswith(PROJECT_PREFIX + "/"))}
    merged_files.update(host_files)
    merged_dirs = {d for d in old_dirs if not (d == PROJECT_PREFIX or d.startswith(PROJECT_PREFIX + "/"))}
    merged_dirs.update(host_dirs)
    merged_dirs.update({"/", "/src", PROJECT_PREFIX, *SYSTEM_ROOT_DIRS})
    _validate_project_tree(merged_files, merged_dirs)

    # The candidate is a byte-for-byte copy; only its FAT32 partition and MBR
    # partition entry are rewritten. The existing BIOS kernel area is retained.
    temp = image.with_name(f".{image.name}.fat32-{os.getpid()}.tmp")
    try:
        _copy_image_to_temp(image, temp)
        build_fat32_image(temp, merged_files, merged_dirs)
        with Fat32Volume(temp) as check:
            actual_files, actual_dirs = check.read_tree()
        if actual_files != merged_files or actual_dirs != merged_dirs:
            missing = sorted(set(merged_files) - set(actual_files))[:5]
            extra = sorted(set(actual_files) - set(merged_files))[:5]
            raise ValueError(f"FAT32 candidate verification failed; missing={missing}, extra={extra}")
        backup, changed = _commit_candidate(image, temp)
    finally:
        temp.unlink(missing_ok=True)

    changed_project = sum(1 for p in set(old_project) | set(new_project)
                          if old_project.get(p) != new_project.get(p))
    print(f"SYNC TO FAT32: {len(new_project)} project files -> /src/IPSOS")
    print(f"UPDATED PROJECT FILES: {changed_project}")
    print(f"DISK WRITES: {changed} changed sectors in candidate")
    print(f"PRESERVED: {len(merged_files) - len(new_project)} non-project guest files")
    print(f"ROOT CHECK: /src and /src/IPSOS exist; filesystem={old_kind} -> FAT32")
    if backup:
        print(f"BACKUP: {backup}")
    return 0


def _host_backup_write(project: Path, rel: str, data: bytes, stamp: str) -> bool:
    target = project / rel
    old = target.read_bytes() if target.is_file() else None
    if old == data:
        return False
    if target.exists() and not target.is_file():
        raise ValueError(f"host path is a directory but guest path is a file: {target}")
    if old is not None:
        backup = project / ".host-sync-backup" / stamp / rel
        backup.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(target, backup)
    target.parent.mkdir(parents=True, exist_ok=True)
    tmp = target.with_name(target.name + f".sync-{os.getpid()}.tmp")
    tmp.write_bytes(data)
    os.replace(tmp, target)
    return True


def command_from(args) -> int:
    image = Path(args.image).resolve()
    project = Path(args.project).resolve()
    files, dirs, kind = _load_any_volume(image)
    guest = _guest_source_subset(files)
    if not guest:
        raise ValueError("/src/IPSOS is empty in guest volume; refusing to alter host source tree")
    stamp = _dt.datetime.now().strftime("%Y%m%d-%H%M%S-%f")
    changed = 0
    for rel, data in sorted(guest.items()):
        changed += int(_host_backup_write(project, rel, data, stamp))
    host_dirs = {d[len(PROJECT_PREFIX) + 1:] for d in dirs
                 if d.startswith(PROJECT_PREFIX + "/")}
    created = 0
    for rel in sorted((d for d in host_dirs if d), key=lambda x: (x.count("/"), x)):
        target = project / rel
        if target.exists() and not target.is_dir():
            raise ValueError(f"guest directory collides with host file: {target}")
        if not target.exists():
            target.mkdir(parents=True, exist_ok=True)
            created += 1
    print(f"SYNC FROM {kind}: wrote {changed} changed guest files; created {created} directories; removed 0 host files")
    print("SAFE MODE: host-only files/directories were preserved; replaced files have timestamped backups")
    return 0


def command_check(args) -> int:
    files, dirs, kind = _load_any_volume(Path(args.image).resolve())
    guest = _guest_source_subset(files)
    host_files_abs, host_dirs_abs = walk_project(Path(args.project).resolve())
    host = _host_source_subset(host_files_abs)
    host_dirs = {d[len(PROJECT_PREFIX) + 1:] for d in host_dirs_abs
                 if d.startswith(PROJECT_PREFIX + "/")}
    guest_dirs = {d[len(PROJECT_PREFIX) + 1:] for d in dirs
                  if d.startswith(PROJECT_PREFIX + "/")}
    diffs = []
    for path in sorted(set(host) | set(guest)):
        if host.get(path) != guest.get(path):
            diffs.append("FILE " + path)
    for path in sorted(host_dirs | guest_dirs):
        if (path in host_dirs) != (path in guest_dirs):
            diffs.append("DIR " + path)
    if PROJECT_PREFIX not in dirs or "/src" not in dirs:
        diffs.append("DIR /src/IPSOS")
    if diffs:
        print(f"SOURCE TREE DIFF ({kind}): {len(diffs)} mismatches")
        for item in diffs[:100]:
            print(" ", item)
        return 1
    print(f"SOURCE TREE MATCH ({kind}): {len(host)} files, {len(host_dirs)} directories; host and guest /src/IPSOS are identical")
    return 0


def command_inspect(args) -> int:
    files, dirs, kind = _load_any_volume(Path(args.image).resolve())
    roots = sorted(p for p in dirs if p.count("/") == 1 and p != "/")
    print(f"Filesystem: {kind}")
    print("Root directories:")
    for path in roots:
        print(f"  {path}/")
    print(f"/src present: {'yes' if '/src' in dirs else 'NO'}")
    print(f"/src/IPSOS present: {'yes' if PROJECT_PREFIX in dirs else 'NO'}")
    print(f"/src/IPSOS/Buildfile present: {'yes' if PROJECT_PREFIX + '/Buildfile' in files else 'NO'}")
    print(f"Files: {len(files)}; directories: {len(dirs)}")
    return 0


def command_format(args) -> int:
    image = Path(args.image).resolve()
    if image.exists() and image.stat().st_size:
        if not args.force:
            raise ValueError("refusing to format a non-empty image without --force")
        # A forced format is still performed transactionally and retains the
        # BIOS/kernel region; all old filesystem files are intentionally dropped.
    else:
        image.parent.mkdir(parents=True, exist_ok=True)
        image.write_bytes(bytes(64 * 1024 * 1024))
    if image.stat().st_size < 40 * 1024 * 1024:
        raise ValueError("image is too small for FAT32")
    temp = image.with_name(f".{image.name}.format-{os.getpid()}.tmp")
    try:
        _copy_image_to_temp(image, temp)
        build_fat32_image(temp, {}, {"/", "/src", PROJECT_PREFIX, *SYSTEM_ROOT_DIRS})
        with Fat32Volume(temp) as volume:
            f, d = volume.read_tree()
            if f or not {"/", "/src", PROJECT_PREFIX}.issubset(d):
                raise ValueError("formatted FAT32 verification failed")
        backup, changed = _commit_candidate(image, temp)
    finally:
        temp.unlink(missing_ok=True)
    print(f"FORMATTED FAT32: {image} ({image.stat().st_size} bytes), {changed} changed sectors")
    if backup:
        print(f"BACKUP: {backup}")
    return 0


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode", choices=("to", "from", "check", "inspect", "format"))
    parser.add_argument("--image", default="ipsos.img")
    parser.add_argument("--project", default=".")
    parser.add_argument("--force", action="store_true", help="overwrite guest project tree / confirm destructive format")
    args = parser.parse_args()
    try:
        if args.mode == "to":
            return command_to(args)
        if args.mode == "from":
            return command_from(args)
        if args.mode == "check":
            return command_check(args)
        if args.mode == "inspect":
            return command_inspect(args)
        return command_format(args)
    except (OSError, ValueError, struct.error) as exc:
        print(f"fat32_sync: error: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())
