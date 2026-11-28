#!/usr/bin/env python3
"""Keep the host IPSOS project and /src/IPSOS inside ipsos.img in sync.

Supports the original IPSFS v2 image and the current IPSFS v3 layout.
Host-to-image sync patches only changed IPSFS files/inodes/directory entries.
It never zeroes or rebuilds the full data volume. A private candidate image and
verified backup are used so failures cannot replace the original image.
"""
from __future__ import annotations
import argparse
import hashlib
import os
import shutil
import struct
import sys
import time
from pathlib import Path

SECTOR = 512
START_LBA = 2048
V3_BLOCKS = 65536
V3_MAGIC = 0x49505333
V2_MAGIC = 0x49505346
V3_INODES = 512
V3_NAME = 44
V3_DIRECT = 110
V3_INDIRECT = 128
V3_SUPER_BLOCKS = 18
V3_INODE_START = 18
V3_DATA_START = 530
V3_BLOCK_BITMAP_BYTES = 8192
V3_INODE_BITMAP_BYTES = 64
V3_MAX_FILE_BLOCKS = V3_DIRECT + V3_INDIRECT + V3_INDIRECT * V3_INDIRECT
V3_MAX_FILE_SIZE = V3_MAX_FILE_BLOCKS * SECTOR

SKIP_DIRS = {".git", "build", "bin", "__pycache__", ".pytest_cache", ".mypy_cache", ".host-sync-backup", ".ipsos-sync-backups"}
SKIP_SUFFIXES = {".o", ".a", ".so", ".elf", ".bin", ".img", ".exe", ".pyc"}
SKIP_NAMES = {"ipsos.img"}

# These top-level system directories are part of the IPSOS root layout even
# when currently empty. Keep them present when rebuilding the volume.
SYSTEM_ROOT_DIRS = {"/apps", "/programs", "/sys", "/usr"}


def should_skip(rel: Path) -> bool:
    if any(part in SKIP_DIRS for part in rel.parts):
        return True
    if rel.name in SKIP_NAMES:
        return True
    if rel.suffix.lower() in SKIP_SUFFIXES:
        return True
    return False


def read_u32(data: bytes, off: int) -> int:
    return struct.unpack_from("<I", data, off)[0]


def read_block(f, block: int) -> bytes:
    f.seek(START_LBA * SECTOR + block * SECTOR)
    data = f.read(SECTOR)
    if len(data) != SECTOR:
        raise ValueError(f"short read on filesystem block {block}")
    return data


def read_inode_v3(f, inode_num: int):
    raw = read_block(f, V3_INODE_START + inode_num)
    vals = struct.unpack("<BBHI110I2I14I", raw)
    return {"type": vals[0], "size": vals[3], "direct": list(vals[4:114]),
            "indirect": vals[114], "double": vals[115]}


def block_for_v3(f, inode, logical: int) -> int:
    if logical < V3_DIRECT:
        return inode["direct"][logical]
    logical -= V3_DIRECT
    if logical < V3_INDIRECT:
        ptr = inode["indirect"]
        if not ptr:
            return 0
        table = read_block(f, ptr)
        return read_u32(table, logical * 4)
    logical -= V3_INDIRECT
    if logical >= V3_INDIRECT * V3_INDIRECT or not inode["double"]:
        return 0
    outer = read_block(f, inode["double"])
    second = read_u32(outer, (logical // V3_INDIRECT) * 4)
    if not second:
        return 0
    inner = read_block(f, second)
    return read_u32(inner, (logical % V3_INDIRECT) * 4)


def read_inode_v2(f, inode_num: int):
    raw = read_block(f, 6 + inode_num)
    inode_type = raw[0]
    size = read_u32(raw, 4)
    blocks = list(struct.unpack_from("<126I", raw, 8))
    return {"type": inode_type, "size": size, "direct": blocks}


def _bit_is_set(bitmap: bytes, bit: int) -> bool:
    return bool(bitmap[bit // 8] & (1 << (bit % 8)))


def _check_allocated(bitmap: bytes, bit: int, what: str) -> None:
    if bit < 0 or bit // 8 >= len(bitmap) or not _bit_is_set(bitmap, bit):
        raise ValueError(f"{what} {bit} is not marked allocated in IPSFS bitmap")


def read_tree_v3(f, total_inodes: int, total_blocks: int):
    """Read and strictly validate a v3 tree before it can be rewritten.

    This is deliberately fail-closed: unreachable allocated inodes, orphaned
    allocated blocks, duplicate references, malformed names and bad pointers
    abort sync instead of silently dropping data during a rebuild.
    """
    super_area = b"".join(read_block(f, i) for i in range(V3_SUPER_BLOCKS))
    inode_bitmap = super_area[16:16 + V3_INODE_BITMAP_BYTES]
    block_bitmap = super_area[16 + V3_INODE_BITMAP_BYTES:
                                16 + V3_INODE_BITMAP_BYTES + V3_BLOCK_BITMAP_BYTES]
    if len(inode_bitmap) != V3_INODE_BITMAP_BYTES or len(block_bitmap) != V3_BLOCK_BITMAP_BYTES:
        raise ValueError("short IPSFS v3 bitmaps")

    result: dict[str, bytes] = {}
    directories: set[str] = {"/"}
    seen_inodes: set[int] = set()
    used_blocks: set[int] = set()
    pointer_cache: dict[tuple[int, str], bytes] = {}
    pointer_owners: dict[int, str] = {}

    for b in range(V3_DATA_START):
        _check_allocated(block_bitmap, b, "reserved metadata block")

    def take_block(block: int, owner: str, kind: str) -> bytes:
        if block < V3_DATA_START or block >= total_blocks:
            raise ValueError(f"{owner}: {kind} block {block} outside data area")
        _check_allocated(block_bitmap, block, f"{owner} {kind} block")
        if block in used_blocks:
            raise ValueError(f"{owner}: duplicate block reference {block}")
        used_blocks.add(block)
        data = read_block(f, block)
        return data

    def pointer_block(block: int, owner: str, kind: str) -> bytes:
        key = (block, owner)
        if key in pointer_cache:
            return pointer_cache[key]
        if block in pointer_owners and pointer_owners[block] != owner:
            raise ValueError(f"{owner}: shared pointer block {block} also used by {pointer_owners[block]}")
        data = take_block(block, owner, kind)
        pointer_owners[block] = owner
        pointer_cache[key] = data
        return data

    def logical_block(inode, logical: int, owner: str) -> int:
        if logical < V3_DIRECT:
            return inode["direct"][logical]
        n = logical - V3_DIRECT
        if n < V3_INDIRECT:
            ptr = inode["indirect"]
            if not ptr:
                return 0
            table = pointer_block(ptr, owner, "single-indirect")
            return read_u32(table, n * 4)
        n -= V3_INDIRECT
        if n >= V3_INDIRECT * V3_INDIRECT or not inode["double"]:
            return 0
        outer = pointer_block(inode["double"], owner, "double-indirect-root")
        second = read_u32(outer, (n // V3_INDIRECT) * 4)
        if not second:
            return 0
        inner = pointer_block(second, owner, "double-indirect-leaf")
        return read_u32(inner, (n % V3_INDIRECT) * 4)

    def walk(path: str, ino: int):
        if ino <= 0 or ino >= total_inodes:
            raise ValueError(f"{path}: inode {ino} outside inode table")
        _check_allocated(inode_bitmap, ino, f"inode for {path}")
        if ino in seen_inodes:
            raise ValueError(f"duplicate/cyclic inode reference: {path} -> inode {ino}")
        seen_inodes.add(ino)
        inode = read_inode_v3(f, ino)
        typ, size = inode["type"], inode["size"]
        if typ == 1:
            if size > V3_MAX_FILE_SIZE:
                raise ValueError(f"file {path} exceeds IPSFS v3 maximum")
            out = bytearray()
            count = (size + SECTOR - 1) // SECTOR
            for i in range(count):
                b = logical_block(inode, i, path)
                if not b:
                    raise ValueError(f"file {path}: missing logical block {i}")
                out += take_block(b, path, "data")
            result[path] = bytes(out[:size])
            return
        if typ != 2:
            raise ValueError(f"{path}: allocated inode {ino} has invalid type {typ}")
        if size % SECTOR:
            raise ValueError(f"directory {path}: size {size} is not sector aligned")
        directories.add(path)
        names: set[str] = set()
        for bi in range(size // SECTOR):
            b = logical_block(inode, bi, path)
            if not b:
                raise ValueError(f"directory {path}: missing block {bi}")
            raw = take_block(b, path, "directory")
            for j in range(SECTOR // 48):
                off = j * 48
                child = read_u32(raw, off)
                name_raw = raw[off + 4:off + 48]
                if not child:
                    continue
                if b"\0" not in name_raw:
                    raise ValueError(f"directory {path}: unterminated name in entry {j}")
                try:
                    name = name_raw.split(b"\0", 1)[0].decode("utf-8", "strict")
                except UnicodeDecodeError as exc:
                    raise ValueError(f"directory {path}: invalid UTF-8 name") from exc
                if not name or name in (".", "..") or "/" in name:
                    raise ValueError(f"directory {path}: invalid entry name {name!r}")
                if name in names:
                    raise ValueError(f"directory {path}: duplicate entry name {name!r}")
                names.add(name)
                child_path = (path.rstrip("/") + "/" + name) if path != "/" else "/" + name
                walk(child_path, child)

    if not _bit_is_set(inode_bitmap, 0):
        raise ValueError("IPSFS v3 reserved inode 0 bit is not set")
    walk("/", 1)
    if read_inode_v3(f, 1)["type"] != 2:
        raise ValueError("IPSFS v3 root inode is not a directory")

    allocated_inodes = {i for i in range(1, total_inodes) if _bit_is_set(inode_bitmap, i)}
    orphan_inodes = allocated_inodes - seen_inodes
    if orphan_inodes:
        sample = ", ".join(map(str, sorted(orphan_inodes)[:12]))
        raise ValueError(f"IPSFS v3 contains unreachable allocated inodes ({len(orphan_inodes)}): {sample}; refusing lossy sync")

    allocated_blocks = {b for b in range(V3_DATA_START, total_blocks) if _bit_is_set(block_bitmap, b)}
    orphan_blocks = allocated_blocks - used_blocks
    if orphan_blocks:
        sample = ", ".join(map(str, sorted(orphan_blocks)[:12]))
        raise ValueError(f"IPSFS v3 contains allocated but unreferenced blocks ({len(orphan_blocks)}): {sample}; refusing lossy sync")
    return result, directories


def read_tree_v2(f, total_inodes: int, total_blocks: int):
    """Strict reader for the original v2 format (128 inodes, 28-byte names)."""
    super_area = b"".join(read_block(f, i) for i in range(6))
    inode_bitmap = super_area[16:32]
    block_bitmap = super_area[32:32 + ((18432 + 7) // 8)]
    result: dict[str, bytes] = {}
    directories: set[str] = {"/"}
    seen_inodes: set[int] = set()
    used_blocks: set[int] = set()

    for b in range(134):
        _check_allocated(block_bitmap, b, "legacy reserved metadata block")

    def take_block(block: int, owner: str, kind: str) -> bytes:
        if block < 134 or block >= total_blocks:
            raise ValueError(f"{owner}: legacy {kind} block {block} outside data area")
        _check_allocated(block_bitmap, block, f"{owner} legacy {kind} block")
        if block in used_blocks:
            raise ValueError(f"{owner}: duplicate legacy block reference {block}")
        used_blocks.add(block)
        return read_block(f, block)

    def walk(path: str, ino: int):
        if ino <= 0 or ino >= total_inodes:
            raise ValueError(f"{path}: legacy inode {ino} outside inode table")
        _check_allocated(inode_bitmap, ino, f"legacy inode for {path}")
        if ino in seen_inodes:
            raise ValueError(f"duplicate/cyclic legacy inode reference: {path} -> inode {ino}")
        seen_inodes.add(ino)
        inode = read_inode_v2(f, ino)
        typ, size = inode["type"], inode["size"]
        if typ == 1:
            if size > 126 * SECTOR:
                raise ValueError(f"legacy file {path} exceeds direct-block capacity")
            out = bytearray()
            for i in range((size + SECTOR - 1) // SECTOR):
                b = inode["direct"][i]
                if not b:
                    raise ValueError(f"legacy file {path}: missing block {i}")
                out += take_block(b, path, "data")
            result[path] = bytes(out[:size])
            return
        if typ != 2:
            raise ValueError(f"{path}: allocated legacy inode {ino} has invalid type {typ}")
        if size % SECTOR:
            raise ValueError(f"legacy directory {path}: size is not sector aligned")
        directories.add(path)
        names: set[str] = set()
        for bi in range(size // SECTOR):
            b = inode["direct"][bi]
            if not b:
                raise ValueError(f"legacy directory {path}: missing block {bi}")
            raw = take_block(b, path, "directory")
            for j in range(SECTOR // 32):
                off = j * 32
                child = read_u32(raw, off)
                name_raw = raw[off + 4:off + 32]
                if not child:
                    continue
                if b"\0" not in name_raw:
                    raise ValueError(f"legacy directory {path}: unterminated name in entry {j}")
                try:
                    name = name_raw.split(b"\0", 1)[0].decode("utf-8", "strict")
                except UnicodeDecodeError as exc:
                    raise ValueError(f"legacy directory {path}: invalid UTF-8 name") from exc
                if not name or name in (".", "..") or "/" in name:
                    raise ValueError(f"legacy directory {path}: invalid entry name {name!r}")
                if name in names:
                    raise ValueError(f"legacy directory {path}: duplicate entry name {name!r}")
                names.add(name)
                child_path = (path.rstrip("/") + "/" + name) if path != "/" else "/" + name
                walk(child_path, child)

    if not _bit_is_set(inode_bitmap, 0):
        raise ValueError("legacy IPSFS reserved inode 0 bit is not set")
    walk("/", 1)
    if read_inode_v2(f, 1)["type"] != 2:
        raise ValueError("legacy IPSFS root inode is not a directory")
    allocated_inodes = {i for i in range(1, total_inodes) if _bit_is_set(inode_bitmap, i)}
    orphan_inodes = allocated_inodes - seen_inodes
    if orphan_inodes:
        sample = ", ".join(map(str, sorted(orphan_inodes)[:12]))
        raise ValueError(f"legacy IPSFS contains unreachable allocated inodes ({len(orphan_inodes)}): {sample}; refusing lossy sync")
    allocated_blocks = {b for b in range(134, total_blocks) if _bit_is_set(block_bitmap, b)}
    orphan_blocks = allocated_blocks - used_blocks
    if orphan_blocks:
        sample = ", ".join(map(str, sorted(orphan_blocks)[:12]))
        raise ValueError(f"legacy IPSFS contains allocated but unreferenced blocks ({len(orphan_blocks)}): {sample}; refusing lossy sync")
    return result, directories


def load_volume(image: Path) -> tuple[dict[str, bytes], set[str]]:
    if not image.exists() or image.stat().st_size < (START_LBA + 6) * SECTOR:
        return {}, {"/"}
    with image.open("rb") as f:
        head = read_block(f, 0)
        magic, inodes, blocks, root = struct.unpack_from("<IIII", head, 0)
        if magic == V3_MAGIC and inodes == V3_INODES and root == 1 and V3_DATA_START <= blocks <= V3_BLOCKS:
            return read_tree_v3(f, inodes, blocks)
        if magic == V2_MAGIC and inodes == 128 and root == 1 and 134 <= blocks <= 18432:
            return read_tree_v2(f, inodes, blocks)
        if magic == 0:
            # A blank superblock is accepted only for an actually blank volume.
            # A damaged signature must never be treated as an empty filesystem.
            f.seek(START_LBA * SECTOR)
            probe = f.read(min(V3_BLOCKS * SECTOR, image.stat().st_size - START_LBA * SECTOR))
            if any(probe):
                raise ValueError("IPSFS superblock is blank but volume contains non-zero data; refusing to overwrite unknown filesystem")
            return {}, {"/"}
        raise ValueError(f"unsupported IPSFS superblock: magic=0x{magic:08x}, inodes={inodes}, blocks={blocks}")

def walk_project(project: Path) -> tuple[dict[str, bytes], set[str]]:
    files: dict[str, bytes] = {}
    directories: set[str] = {"/src/IPSOS"}
    for base, dirs, names in os.walk(project):
        base_p = Path(base)
        rel_base = base_p.relative_to(project)
        if rel_base.parts:
            directories.add("/src/IPSOS/" + rel_base.as_posix())
        dirs[:] = sorted(d for d in dirs if not should_skip((base_p / d).relative_to(project)))
        for dirname in dirs:
            rel_dir = (base_p / dirname).relative_to(project)
            directories.add("/src/IPSOS/" + rel_dir.as_posix())
        for name in sorted(names):
            p = base_p / name
            rel = p.relative_to(project)
            if should_skip(rel) or not p.is_file() or p.name == "tcc":
                continue
            guest = "/src/IPSOS/" + rel.as_posix()
            if len(p.name.encode("utf-8")) >= V3_NAME:
                raise ValueError(f"filename too long for IPSFS ({V3_NAME-1} bytes): {rel}")
            data = p.read_bytes()
            if len(data) > V3_MAX_FILE_SIZE:
                raise ValueError(f"file too large for IPSFS: {rel}")
            files[guest] = data
    return files, directories


def rebuild_v3(image: Path, tree: dict[str, bytes], explicit_dirs: set[str] | None = None):
    """Format/build a v3 volume from scratch; only for blank images and test fixtures."""
    image_bytes = (START_LBA + V3_BLOCKS) * SECTOR
    image.parent.mkdir(parents=True, exist_ok=True)
    if not image.exists():
        image.touch()
    if image.stat().st_size < image_bytes:
        with image.open("r+b") as f:
            f.truncate(image_bytes)

    # Build directory tree, including explicitly preserved empty directories.
    dirs = {"/"}
    if explicit_dirs:
        dirs.update(explicit_dirs)
    dirs.update(SYSTEM_ROOT_DIRS)
    for path in tree:
        parts = path.strip("/").split("/")
        for i in range(1, len(parts)):
            dirs.add("/" + "/".join(parts[:i]))
    if any(not p.startswith("/") or p == "/" or "//" in p or p.endswith("/") for p in dirs if p != "/"):
        raise ValueError("invalid directory path while rebuilding IPSFS")
    collisions = set(tree) & dirs
    if collisions:
        raise ValueError("file/directory path collision: " + ", ".join(sorted(collisions)[:5]))
    for path in dirs:
        if path != "/" and len(path.rsplit("/", 1)[-1].encode("utf-8")) >= V3_NAME:
            raise ValueError(f"directory name too long for IPSFS: {path}")
    nodes = [(p, 2) for p in dirs if p != "/"] + [(p, 1) for p in tree]
    nodes.sort(key=lambda x: (x[0].count("/"), x[0]))
    inode_of = {"/": 1}
    next_ino = 2
    for path, _typ in nodes:
        if path in inode_of:
            continue
        inode_of[path] = next_ino
        next_ino += 1
    if next_ino > V3_INODES:
        raise ValueError(f"too many files/directories: {next_ino-1} inodes used, limit {V3_INODES}")

    inode_bitmap = bytearray(V3_INODE_BITMAP_BYTES)
    inode_bitmap[0] |= 0x03
    for ino in inode_of.values():
        inode_bitmap[ino // 8] |= 1 << (ino % 8)
    block_bitmap = bytearray(V3_BLOCK_BITMAP_BYTES)
    for b in range(V3_DATA_START):
        block_bitmap[b // 8] |= 1 << (b % 8)
    next_block = V3_DATA_START
    blocks: dict[int, bytes] = {}
    inodes: dict[int, bytes] = {}

    def alloc_block(data: bytes | None = None) -> int:
        nonlocal next_block
        if next_block >= V3_BLOCKS:
            raise ValueError("IPSFS volume is out of free blocks")
        b = next_block
        next_block += 1
        block_bitmap[b // 8] |= 1 << (b % 8)
        blocks[b] = (data or bytes(SECTOR))[:SECTOR].ljust(SECTOR, b"\0")
        return b

    def write_ptr_block(values: list[int]) -> int:
        raw = bytearray(SECTOR)
        struct.pack_into("<128I", raw, 0, *(values[:128] + [0] * max(0, 128-len(values))))
        return alloc_block(bytes(raw))

    def store_data_blocks(data: bytes):
        logical_blocks = [data[i:i+SECTOR].ljust(SECTOR, b"\0") for i in range(0, len(data), SECTOR)]
        direct = [0] * V3_DIRECT
        indirect = 0
        double = 0
        physical = [alloc_block(b) for b in logical_blocks]
        for i, b in enumerate(physical[:V3_DIRECT]):
            direct[i] = b
        rest = physical[V3_DIRECT:]
        if rest:
            single = rest[:V3_INDIRECT]
            indirect = write_ptr_block(single)
            rest = rest[V3_INDIRECT:]
        if rest:
            outer_values=[]
            for i in range(0, len(rest), V3_INDIRECT):
                outer_values.append(write_ptr_block(rest[i:i+V3_INDIRECT]))
            double = write_ptr_block(outer_values)
        return direct, indirect, double

    # Allocate file inodes.
    for path, data in tree.items():
        ino = inode_of[path]
        direct, indirect, double = store_data_blocks(data)
        raw = struct.pack("<BBHI110I2I14I", 1, 0, 0, len(data), *direct, indirect, double, *([0]*14))
        inodes[ino] = raw

    # Directory inodes and their entry blocks. Ten entries fit in one 512-byte block.
    children: dict[str, list[str]] = {d: [] for d in dirs}
    for path in list(dirs) + list(tree):
        if path == "/":
            continue
        parent = path.rsplit("/", 1)[0] or "/"
        children.setdefault(parent, []).append(path)
    for path in sorted(dirs, key=lambda x: x.count("/"), reverse=True):
        entries = sorted(children.get(path, []), key=lambda x: x.rsplit("/",1)[-1])
        dir_blocks=[]
        for base in range(0, len(entries), 10):
            raw=bytearray(SECTOR)
            chunk=entries[base:base+10]
            for j, child in enumerate(chunk):
                name=child.rsplit("/",1)[-1].encode("utf-8")
                if len(name)>=V3_NAME:
                    raise ValueError(f"IPSFS name too long: {child}")
                struct.pack_into("<I44s", raw, j*48, inode_of[child], name.ljust(V3_NAME,b"\0"))
            dir_blocks.append(alloc_block(bytes(raw)))
        direct=[0]*V3_DIRECT; indirect=0; double=0
        for i,b in enumerate(dir_blocks[:V3_DIRECT]): direct[i]=b
        if len(dir_blocks)>V3_DIRECT:
            indirect=write_ptr_block(dir_blocks[V3_DIRECT:V3_DIRECT+V3_INDIRECT])
        if len(dir_blocks)>V3_DIRECT+V3_INDIRECT:
            rest=dir_blocks[V3_DIRECT+V3_INDIRECT:]
            outer=[]
            for i in range(0,len(rest),V3_INDIRECT): outer.append(write_ptr_block(rest[i:i+V3_INDIRECT]))
            double=write_ptr_block(outer)
        ino=inode_of[path]
        size=len(dir_blocks)*SECTOR
        inodes[ino]=struct.pack("<BBHI110I2I14I",2,0,0,size,*direct,indirect,double,*([0]*14))

    # Serialize superblock, inode table and block data.
    super_raw=struct.pack("<IIII64s8192s",V3_MAGIC,V3_INODES,V3_BLOCKS,1,bytes(inode_bitmap),bytes(block_bitmap))
    super_area=super_raw.ljust(V3_SUPER_BLOCKS*SECTOR,b"\0")
    with image.open("r+b") as f:
        f.seek(START_LBA*SECTOR)
        # Zero exactly the IPSFS v3 volume; boot/kernel LBAs before it are retained.
        zero=bytes(1024*1024)
        left=V3_BLOCKS*SECTOR
        while left:
            part=zero if left>=len(zero) else zero[:left]
            f.write(part); left-=len(part)
        f.seek(START_LBA*SECTOR); f.write(super_area)
        for ino in range(V3_INODES):
            raw=inodes.get(ino,bytes(SECTOR))
            f.seek((START_LBA+V3_INODE_START+ino)*SECTOR); f.write(raw)
        for block, raw in blocks.items():
            f.seek((START_LBA+block)*SECTOR); f.write(raw)
        f.flush(); os.fsync(f.fileno())
    return len(inode_of)-1, len(blocks)


def host_tree_from_guest(tree: dict[str, bytes]) -> dict[str, bytes]:
    prefix="/src/IPSOS/"
    return {p[len(prefix):]:data for p,data in tree.items() if p.startswith(prefix) and p!=prefix}


def host_dirs_from_guest(directories: set[str]) -> set[str]:
    prefix="/src/IPSOS"
    return {p[len(prefix):].lstrip("/") for p in directories
            if p == prefix or p.startswith(prefix + "/")}


def project_tree_paths(files: dict[str, bytes], directories: set[str]):
    prefix="/src/IPSOS/"
    host_files={p[len(prefix):]:data for p,data in files.items() if p.startswith(prefix)}
    host_dirs=host_dirs_from_guest(directories)
    host_dirs.discard("")
    return host_files, host_dirs


def _hash_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def _expected_dirs(files: dict[str, bytes], explicit_dirs: set[str]) -> set[str]:
    dirs = {"/"} | set(explicit_dirs) | set(SYSTEM_ROOT_DIRS)
    for path in list(files) + list(dirs):
        if path == "/":
            continue
        parts = path.strip("/").split("/")
        for i in range(1, len(parts)):
            dirs.add("/" + "/".join(parts[:i]))
    return dirs



def _get_inode_storage(f, inode: dict) -> tuple[list[int], list[int]]:
    """Return (data blocks, pointer blocks) for one v3 inode without rewriting it."""
    count = (inode["size"] + SECTOR - 1) // SECTOR if inode["type"] == 1 else inode["size"] // SECTOR
    data_blocks: list[int] = []
    pointer_blocks: list[int] = []
    for i in range(min(count, V3_DIRECT)):
        b = inode["direct"][i]
        if not b:
            raise ValueError(f"inode has missing direct block {i}")
        data_blocks.append(b)
    remain = max(0, count - V3_DIRECT)
    if remain:
        ptr = inode["indirect"]
        if not ptr or ptr < V3_DATA_START:
            raise ValueError("inode has invalid single-indirect block")
        pointer_blocks.append(ptr)
        table = read_block(f, ptr)
        n = min(remain, V3_INDIRECT)
        for i in range(n):
            b = read_u32(table, i * 4)
            if not b:
                raise ValueError(f"inode has missing single-indirect data block {i}")
            data_blocks.append(b)
        remain -= n
    if remain:
        root = inode["double"]
        if not root or root < V3_DATA_START:
            raise ValueError("inode has invalid double-indirect root")
        pointer_blocks.append(root)
        outer = read_block(f, root)
        leaves = (remain + V3_INDIRECT - 1) // V3_INDIRECT
        for oi in range(leaves):
            leaf = read_u32(outer, oi * 4)
            if not leaf or leaf < V3_DATA_START:
                raise ValueError(f"inode has invalid double-indirect leaf {oi}")
            pointer_blocks.append(leaf)
            inner = read_block(f, leaf)
            n = min(remain, V3_INDIRECT)
            for i in range(n):
                b = read_u32(inner, i * 4)
                if not b:
                    raise ValueError(f"inode has missing double-indirect data block {oi}:{i}")
                data_blocks.append(b)
            remain -= n
    return data_blocks, pointer_blocks


def scan_v3_nodes(f, total_inodes: int) -> dict[str, dict]:
    """Map every live path to its inode and physical storage, retaining inode IDs."""
    nodes: dict[str, dict] = {}
    seen: set[int] = set()

    def walk(path: str, ino: int):
        if ino <= 0 or ino >= total_inodes or ino in seen:
            raise ValueError(f"invalid or repeated inode while scanning: {path} -> {ino}")
        seen.add(ino)
        inode = read_inode_v3(f, ino)
        if inode["type"] not in (1, 2):
            raise ValueError(f"invalid inode type at {path}: {inode['type']}")
        data_blocks, pointer_blocks = _get_inode_storage(f, inode)
        node = dict(inode)
        node.update({"ino": ino, "data_blocks": data_blocks,
                     "pointer_blocks": pointer_blocks, "entries": {}})
        nodes[path] = node
        if inode["type"] != 2:
            return
        names = set()
        for bi, block in enumerate(data_blocks):
            raw = read_block(f, block)
            for slot in range(SECTOR // 48):
                off = slot * 48
                child_ino = read_u32(raw, off)
                name_raw = raw[off + 4:off + 48]
                if not child_ino:
                    continue
                if b"\0" not in name_raw:
                    raise ValueError(f"{path}: unterminated directory entry")
                name = name_raw.split(b"\0", 1)[0].decode("utf-8", "strict")
                if not name or name in (".", "..") or "/" in name or name in names:
                    raise ValueError(f"{path}: invalid/duplicate directory entry {name!r}")
                names.add(name)
                child_path = (path.rstrip("/") + "/" + name) if path != "/" else "/" + name
                node["entries"][name] = {"inode": child_ino, "block": block, "slot": slot}
                walk(child_path, child_ino)

    walk("/", 1)
    return nodes


def _bit_set(bitmap: bytearray, bit: int):
    bitmap[bit // 8] |= 1 << (bit % 8)


def _bit_clear(bitmap: bytearray, bit: int):
    bitmap[bit // 8] &= ~(1 << (bit % 8))


def _bit_get(bitmap: bytearray, bit: int) -> bool:
    return bool(bitmap[bit // 8] & (1 << (bit % 8)))


def _pack_inode(typ: int, size: int, direct: list[int], indirect: int, double: int) -> bytes:
    return struct.pack("<BBHI110I2I14I", typ, 0, 0, size, *direct,
                       indirect, double, *([0] * 14))


def _write_inode_sector(f, ino: int, raw: bytes):
    if len(raw) != SECTOR:
        raise ValueError("inode serialization must be exactly one sector")
    f.seek((START_LBA + V3_INODE_START + ino) * SECTOR)
    f.write(raw)


def _write_fs_block(f, block: int, raw: bytes):
    if len(raw) != SECTOR:
        raise ValueError("filesystem block write must be exactly one sector")
    f.seek((START_LBA + block) * SECTOR)
    f.write(raw)


def _allocate_inode(inode_bitmap: bytearray) -> int:
    for ino in range(2, V3_INODES):
        if not _bit_get(inode_bitmap, ino):
            _bit_set(inode_bitmap, ino)
            return ino
    raise ValueError("IPSFS inode table is full")


def _allocate_block(block_bitmap: bytearray) -> int:
    for block in range(V3_DATA_START, V3_BLOCKS):
        if not _bit_get(block_bitmap, block):
            _bit_set(block_bitmap, block)
            return block
    raise ValueError("IPSFS has no free blocks")


def _write_pointer_block(f, block_bitmap: bytearray, values: list[int]) -> int:
    block = _allocate_block(block_bitmap)
    raw = bytearray(SECTOR)
    values = values[:V3_INDIRECT]
    struct.pack_into("<128I", raw, 0, *(values + [0] * (V3_INDIRECT - len(values))))
    _write_fs_block(f, block, bytes(raw))
    return block


def _store_file_data(f, block_bitmap: bytearray, data: bytes):
    direct = [0] * V3_DIRECT
    indirect = 0
    double = 0
    data_blocks = []
    for offset in range(0, len(data), SECTOR):
        block = _allocate_block(block_bitmap)
        chunk = data[offset:offset + SECTOR].ljust(SECTOR, b"\0")
        _write_fs_block(f, block, chunk)
        data_blocks.append(block)
    for i, block in enumerate(data_blocks[:V3_DIRECT]):
        direct[i] = block
    rest = data_blocks[V3_DIRECT:]
    pointer_blocks = []
    if rest:
        indirect = _write_pointer_block(f, block_bitmap, rest[:V3_INDIRECT])
        pointer_blocks.append(indirect)
        rest = rest[V3_INDIRECT:]
    if rest:
        leaves = []
        for i in range(0, len(rest), V3_INDIRECT):
            leaf = _write_pointer_block(f, block_bitmap, rest[i:i + V3_INDIRECT])
            leaves.append(leaf)
            pointer_blocks.append(leaf)
        double = _write_pointer_block(f, block_bitmap, leaves)
        pointer_blocks.append(double)
    return direct, indirect, double, data_blocks, pointer_blocks


def _append_dir_entry(f, block_bitmap: bytearray, parent: dict, name: str, child_ino: int, nodes: dict):
    encoded = name.encode("utf-8")
    if not encoded or len(encoded) >= V3_NAME or "/" in name:
        raise ValueError(f"invalid IPSFS name: {name!r}")
    if name in parent["entries"]:
        raise ValueError(f"directory entry already exists: {name}")
    direct = list(parent["direct"])
    data_blocks = list(parent["data_blocks"])
    target_block = None
    target_slot = None
    for block in data_blocks:
        raw = bytearray(read_block(f, block))
        for slot in range(SECTOR // 48):
            off = slot * 48
            if read_u32(raw, off) == 0:
                target_block, target_slot = block, slot
                struct.pack_into("<I44s", raw, off, child_ino, encoded.ljust(V3_NAME, b"\0"))
                _write_fs_block(f, block, bytes(raw))
                break
        if target_block is not None:
            break
    if target_block is None:
        if len(data_blocks) >= V3_DIRECT:
            raise ValueError("directory exceeds direct-block capacity; refusing unsafe directory growth")
        target_block = _allocate_block(block_bitmap)
        raw = bytearray(SECTOR)
        struct.pack_into("<I44s", raw, 0, child_ino, encoded.ljust(V3_NAME, b"\0"))
        _write_fs_block(f, target_block, bytes(raw))
        target_slot = 0
        direct[len(data_blocks)] = target_block
        data_blocks.append(target_block)
        parent["size"] = len(data_blocks) * SECTOR
        parent["direct"] = direct
        _write_inode_sector(f, parent["ino"], _pack_inode(2, parent["size"], direct,
                                                          parent["indirect"], parent["double"]))
    parent["entries"][name] = {"inode": child_ino, "block": target_block, "slot": target_slot}
    parent["data_blocks"] = data_blocks


def _ensure_directory(f, inode_bitmap, block_bitmap, nodes: dict, path: str):
    if path == "/":
        return nodes["/"]
    if path in nodes:
        if nodes[path]["type"] != 2:
            raise ValueError(f"path component is not a directory: {path}")
        return nodes[path]
    parent_path, name = path.rsplit("/", 1)
    parent_path = parent_path or "/"
    parent = _ensure_directory(f, inode_bitmap, block_bitmap, nodes, parent_path)
    ino = _allocate_inode(inode_bitmap)
    node = {"type": 2, "size": 0, "direct": [0] * V3_DIRECT,
            "indirect": 0, "double": 0, "ino": ino,
            "data_blocks": [], "pointer_blocks": [], "entries": {}}
    _write_inode_sector(f, ino, _pack_inode(2, 0, node["direct"], 0, 0))
    _append_dir_entry(f, block_bitmap, parent, name, ino, nodes)
    nodes[path] = node
    return node


def _store_or_update_file(f, inode_bitmap, block_bitmap, nodes: dict, path: str, data: bytes):
    parent_path, name = path.rsplit("/", 1)
    parent_path = parent_path or "/"
    parent = _ensure_directory(f, inode_bitmap, block_bitmap, nodes, parent_path)
    old = nodes.get(path)
    if old is not None and old["type"] != 1:
        raise ValueError(f"host file collides with existing guest directory: {path}")
    if old is not None and old.get("_content") == data:
        return False
    direct, indirect, double, data_blocks, pointer_blocks = _store_file_data(f, block_bitmap, data)
    if old is None:
        ino = _allocate_inode(inode_bitmap)
    else:
        ino = old["ino"]
    _write_inode_sector(f, ino, _pack_inode(1, len(data), direct, indirect, double))
    if old is None:
        node = {"type": 1, "size": len(data), "direct": direct,
                "indirect": indirect, "double": double, "ino": ino,
                "data_blocks": data_blocks, "pointer_blocks": pointer_blocks,
                "entries": {}, "_content": data}
        _append_dir_entry(f, block_bitmap, parent, name, ino, nodes)
        nodes[path] = node
    else:
        for block in old["data_blocks"] + old["pointer_blocks"]:
            _bit_clear(block_bitmap, block)
        old.update({"size": len(data), "direct": direct, "indirect": indirect,
                    "double": double, "data_blocks": data_blocks,
                    "pointer_blocks": pointer_blocks, "_content": data})
    return True


def _unlink_project_node(f, inode_bitmap, block_bitmap, nodes: dict, path: str):
    node = nodes.get(path)
    if node is None:
        return False
    if node["type"] == 2 and node["entries"]:
        raise ValueError(f"refusing to remove non-empty source directory: {path}")
    parent_path, name = path.rsplit("/", 1)
    parent_path = parent_path or "/"
    parent = nodes.get(parent_path)
    if parent is None:
        raise ValueError(f"missing parent directory while removing {path}")
    entry = parent["entries"].get(name)
    if entry is None:
        raise ValueError(f"missing parent directory entry for {path}")
    raw = bytearray(read_block(f, entry["block"]))
    off = entry["slot"] * 48
    raw[off:off + 48] = bytes(48)
    _write_fs_block(f, entry["block"], bytes(raw))
    del parent["entries"][name]
    for block in node["data_blocks"] + node["pointer_blocks"]:
        _bit_clear(block_bitmap, block)
    _bit_clear(inode_bitmap, node["ino"])
    _write_inode_sector(f, node["ino"], bytes(SECTOR))
    del nodes[path]
    return True


def _write_super_v3(f, inode_bitmap: bytearray, block_bitmap: bytearray):
    raw = struct.pack("<IIII64s8192s", V3_MAGIC, V3_INODES, V3_BLOCKS, 1,
                      bytes(inode_bitmap), bytes(block_bitmap))
    area = raw.ljust(V3_SUPER_BLOCKS * SECTOR, b"\0")
    for block in range(V3_SUPER_BLOCKS):
        new_sector = area[block * SECTOR:(block + 1) * SECTOR]
        old_sector = read_block(f, block)
        if old_sector != new_sector:
            _write_fs_block(f, block, new_sector)


def _incremental_update_candidate(image: Path, host_files: dict[str, bytes], host_dirs: set[str],
                                   prune_project: bool = True) -> tuple[int, set[int]]:
    """Update only changed project files/directories in a copied image.

    Existing inode IDs and all non-project file data blocks are retained. The
    candidate is private until it validates; no whole-volume zero/rebuild occurs.
    """
    with image.open("r+b") as f:
        head = read_block(f, 0)
        magic, total_inodes, total_blocks, root = struct.unpack_from("<IIII", head, 0)
        if magic != V3_MAGIC or total_inodes != V3_INODES or total_blocks != V3_BLOCKS or root != 1:
            raise ValueError("incremental sync requires a valid IPSFS v3 image; legacy v2 needs an explicit migration")
        # Full strict validation catches any data that cannot safely be preserved.
        read_tree_v3(f, total_inodes, total_blocks)
        nodes = scan_v3_nodes(f, total_inodes)
        super_area = b"".join(read_block(f, i) for i in range(V3_SUPER_BLOCKS))
        inode_bitmap = bytearray(super_area[16:16 + V3_INODE_BITMAP_BYTES])
        block_bitmap = bytearray(super_area[16 + V3_INODE_BITMAP_BYTES:
                                            16 + V3_INODE_BITMAP_BYTES + V3_BLOCK_BITMAP_BYTES])
        before_files, before_dirs = read_tree_v3(f, total_inodes, total_blocks)
        before_outside = {p: d for p, d in before_files.items()
                          if not (p == "/src/IPSOS" or p.startswith("/src/IPSOS/"))}
        before_outside_dirs = {p for p in before_dirs
                               if not (p in ("/src", "/src/IPSOS") or p.startswith("/src/IPSOS/"))}

        # Ensure /src and /src/IPSOS and all host directories exist, parent first.
        wanted_dirs = {"/src", "/src/IPSOS"} | set(SYSTEM_ROOT_DIRS) | set(host_dirs)
        for path in sorted(wanted_dirs, key=lambda x: (x.count("/"), x)):
            _ensure_directory(f, inode_bitmap, block_bitmap, nodes, path)

        prefix = "/src/IPSOS/"
        wanted_paths = set(host_files)
        # Host is authoritative only inside /src/IPSOS. Prune stale project paths,
        # never touch data elsewhere in the guest filesystem.
        if prune_project:
            stale_files = [p for p, n in nodes.items()
                           if p.startswith(prefix) and n["type"] == 1 and p not in wanted_paths]
            for path in sorted(stale_files, key=lambda x: x.count("/"), reverse=True):
                _unlink_project_node(f, inode_bitmap, block_bitmap, nodes, path)
            stale_dirs = [p for p, n in nodes.items()
                          if p.startswith(prefix) and n["type"] == 2 and p not in host_dirs]
            for path in sorted(stale_dirs, key=lambda x: x.count("/"), reverse=True):
                if path in nodes and not nodes[path]["entries"]:
                    _unlink_project_node(f, inode_bitmap, block_bitmap, nodes, path)

        changed = 0
        for path, data in sorted(host_files.items()):
            parent_path = path.rsplit("/", 1)[0] or "/"
            _ensure_directory(f, inode_bitmap, block_bitmap, nodes, parent_path)
            old = nodes.get(path)
            if old is not None and old["type"] == 1:
                # Load the bytes from the existing sectors; unchanged files are untouched.
                count = (old["size"] + SECTOR - 1) // SECTOR
                old_data = bytearray()
                for block in old["data_blocks"]:
                    old_data += read_block(f, block)
                old["_content"] = bytes(old_data[:old["size"]])
            if _store_or_update_file(f, inode_bitmap, block_bitmap, nodes, path, data):
                changed += 1

        _write_super_v3(f, inode_bitmap, block_bitmap)
        f.flush()
        os.fsync(f.fileno())
        final_files, final_dirs = read_tree_v3(f, total_inodes, total_blocks)
        for path, data in host_files.items():
            if final_files.get(path) != data:
                raise ValueError(f"incremental sync verification failed for {path}")
        after_outside = {p: d for p, d in final_files.items()
                         if not (p == "/src/IPSOS" or p.startswith("/src/IPSOS/"))}
        after_outside_dirs = {p for p in final_dirs
                              if not (p in ("/src", "/src/IPSOS") or p.startswith("/src/IPSOS/"))}
        if before_outside != after_outside or before_outside_dirs != after_outside_dirs:
            raise ValueError("incremental sync changed data outside /src/IPSOS")
        if "/src" not in final_dirs or "/src/IPSOS" not in final_dirs:
            raise ValueError("incremental sync did not create /src/IPSOS")
        return changed

def validate_host_project(host_abs: dict[str, bytes]) -> None:
    """Reject partial host checkouts before they can replace guest sources."""
    buildfile = host_abs.get("/src/IPSOS/Buildfile")
    if not buildfile:
        raise ValueError("host project has no Buildfile; refusing to replace guest source tree")
    try:
        lines = buildfile.decode("utf-8").splitlines()
    except UnicodeDecodeError as exc:
        raise ValueError("host Buildfile is not UTF-8") from exc
    required = {"Buildfile"}
    for line in lines:
        parts = line.split("#", 1)[0].split()
        if len(parts) == 2 and parts[0] in ("CC", "AS", "H"):
            rel = Path(parts[1])
            if rel.is_absolute() or ".." in rel.parts:
                raise ValueError(f"unsafe path in host Buildfile: {parts[1]}")
            required.add(rel.as_posix())
    present = {p[len("/src/IPSOS/"):] for p in host_abs if p.startswith("/src/IPSOS/")}
    missing = sorted(required - present)
    if missing:
        raise ValueError(
            f"host project is incomplete ({len(missing)} Buildfile inputs missing): "
            + ", ".join(missing[:12]) + "; image was not changed"
        )

def _copy_image_to_temp(image: Path, temp: Path):
    if temp.exists():
        temp.unlink()
    shutil.copy2(image, temp)


def _commit_changed_sectors(image: Path, candidate: Path, backup_dir: Path) -> tuple[Path | None, int]:
    """Back up the image, then write only sectors that differ from the candidate."""
    if image.stat().st_size != candidate.stat().st_size:
        raise ValueError("candidate image size changed; refusing in-place commit")
    if image.stat().st_size % SECTOR:
        raise ValueError("disk image size is not sector-aligned")
    total_sectors = image.stat().st_size // SECTOR
    changed_sectors: list[int] = []
    with image.open("rb") as old, candidate.open("rb") as new:
        for sector in range(total_sectors):
            old_data = old.read(SECTOR)
            new_data = new.read(SECTOR)
            if old_data != new_data:
                if not (START_LBA <= sector < START_LBA + V3_BLOCKS):
                    raise ValueError(f"candidate changed protected sector {sector} outside IPSFS")
                changed_sectors.append(sector)
    if not changed_sectors:
        return None, 0

    backup_dir.mkdir(parents=True, exist_ok=True)
    stamp = time.strftime("%Y%m%d-%H%M%S")
    backup = backup_dir / f"{image.name}.{stamp}.{time.time_ns()}.{os.getpid()}.bak"
    shutil.copy2(image, backup)
    if backup.stat().st_size != image.stat().st_size or _hash_file(backup) != _hash_file(image):
        raise ValueError(f"backup verification failed: {backup}; original image was not changed")

    try:
        with image.open("r+b") as dst, candidate.open("rb") as src:
            i = 0
            while i < len(changed_sectors):
                first = changed_sectors[i]
                last = first
                i += 1
                while i < len(changed_sectors) and changed_sectors[i] == last + 1:
                    last = changed_sectors[i]
                    i += 1
                src.seek(first * SECTOR)
                payload = src.read((last - first + 1) * SECTOR)
                if len(payload) != (last - first + 1) * SECTOR:
                    raise ValueError("short read from candidate while committing sectors")
                dst.seek(first * SECTOR)
                dst.write(payload)
            dst.flush()
            os.fsync(dst.fileno())
        if _hash_file(image) != _hash_file(candidate):
            raise ValueError("post-commit image verification failed")
    except Exception:
        # Restore the original image on any detected write/verification error.
        shutil.copy2(backup, image)
        with image.open("rb") as f:
            os.fsync(f.fileno())
        raise
    return backup, len(changed_sectors)


def _check_v2_migration_extension_is_blank(image: Path, legacy_blocks: int) -> None:
    """The v3 volume is larger than v2; never overwrite unknown bytes past v2."""
    required_size = (START_LBA + V3_BLOCKS) * SECTOR
    if image.stat().st_size < required_size:
        raise ValueError(
            f"image is too small for IPSFS v3 migration ({image.stat().st_size} bytes); "
            "run the non-destructive disk-init target first"
        )
    first = (START_LBA + legacy_blocks) * SECTOR
    last = (START_LBA + V3_BLOCKS) * SECTOR
    with image.open("rb") as f:
        f.seek(first)
        remaining = last - first
        while remaining:
            chunk = f.read(min(1024 * 1024, remaining))
            if not chunk:
                raise ValueError("short read while checking v2-to-v3 migration extension")
            if any(chunk):
                raise ValueError(
                    "v2-to-v3 migration would overwrite non-zero data after the legacy IPSFS extent; "
                    "refusing to touch unknown data"
                )
            remaining -= len(chunk)


def _migrate_v2_to_v3(image: Path, existing_files: dict[str, bytes], existing_dirs: set[str],
                      host_abs: dict[str, bytes], host_dirs: set[str]) -> tuple[Path | None, int]:
    """One-time, fully verified v2->v3 conversion preserving every reachable path."""
    with image.open("rb") as f:
        magic, legacy_inodes, legacy_blocks, root = struct.unpack_from("<IIII", read_block(f, 0), 0)
    if magic != V2_MAGIC or legacy_inodes != 128 or root != 1:
        raise ValueError("unsupported legacy IPSFS header; no migration performed")
    _check_v2_migration_extension_is_blank(image, legacy_blocks)

    project_prefix = "/src/IPSOS"
    preserved_files = {
        p: data for p, data in existing_files.items()
        if p != project_prefix and not p.startswith(project_prefix + "/")
    }
    preserved_dirs = {
        p for p in existing_dirs
        if p != project_prefix and not p.startswith(project_prefix + "/")
    }
    combined_files = dict(preserved_files)
    combined_files.update(host_abs)
    combined_dirs = set(preserved_dirs) | set(host_dirs) | set(SYSTEM_ROOT_DIRS) | {"/src", "/src/IPSOS"}
    expected_dirs = _expected_dirs(combined_files, combined_dirs)

    node_count = len(combined_files) + len(expected_dirs) - 1
    if node_count > V3_INODES - 1:
        raise ValueError(f"v3 inode capacity exceeded during migration: {node_count}, limit {V3_INODES - 1}")
    for path, data in combined_files.items():
        if len(data) > V3_MAX_FILE_SIZE:
            raise ValueError(f"file too large for IPSFS v3: {path} ({len(data)} bytes)")

    temp = image.with_name(f".{image.name}.migrate-v2-{os.getpid()}.tmp")
    backup_dir = image.parent / ".ipsos-sync-backups"
    try:
        _copy_image_to_temp(image, temp)
        rebuild_v3(temp, combined_files, combined_dirs)
        migrated_files, migrated_dirs = load_volume(temp)
        if migrated_files != combined_files:
            missing = sorted(set(combined_files) - set(migrated_files))[:8]
            extra = sorted(set(migrated_files) - set(combined_files))[:8]
            changed = sorted(p for p in set(combined_files) & set(migrated_files)
                             if combined_files[p] != migrated_files[p])[:8]
            raise ValueError(
                f"v2 migration verification failed; missing={missing}, extra={extra}, changed={changed}; "
                "original image remains untouched"
            )
        if migrated_dirs != expected_dirs:
            missing = sorted(expected_dirs - migrated_dirs)[:8]
            extra = sorted(migrated_dirs - expected_dirs)[:8]
            raise ValueError(
                f"v2 migration directory verification failed; missing={missing}, extra={extra}; "
                "original image remains untouched"
            )
        # Prove every reachable user path outside /src/IPSOS survived byte-for-byte.
        for path, data in preserved_files.items():
            if migrated_files.get(path) != data:
                raise ValueError(f"v2 migration changed user data at {path}; original image remains untouched")
        backup, changed_sectors = _commit_changed_sectors(image, temp, backup_dir)
        return backup, changed_sectors
    finally:
        if temp.exists():
            temp.unlink()


def command_to(args):
    image = Path(args.image).resolve()
    project = Path(args.project).resolve()
    if not image.exists():
        raise ValueError(f"image does not exist: {image}; create it explicitly before sync")
    existing_files, existing_dirs = load_volume(image)
    host_abs, host_dirs = walk_project(project)
    validate_host_project(host_abs)
    prefix = "/src/IPSOS/"
    host = {p[len(prefix):]: data for p, data in host_abs.items() if p.startswith(prefix)}
    guest_sources = host_tree_from_guest(existing_files)
    diffs = [p for p in set(host) | set(guest_sources) if host.get(p) != guest_sources.get(p)]
    if guest_sources and diffs and not args.force:
        sample = ", ".join(sorted(diffs)[:8])
        raise ValueError(
            f"host and guest source trees differ ({len(diffs)} files): {sample}. "
            "After editing inside IPSOS, run 'make sync-from-image' first. "
            "To intentionally overwrite guest /src/IPSOS, use '--force'."
        )

    with image.open("rb") as f:
        magic, inodes, total_blocks, root = struct.unpack_from("<IIII", read_block(f, 0), 0)

    backup_dir = image.parent / ".ipsos-sync-backups"
    changed_files = 0
    if magic == V2_MAGIC:
        if inodes != 128 or root != 1 or not (134 <= total_blocks <= 18432):
            raise ValueError("invalid IPSFS v2 header; original image remains untouched")
        backup, changed_sectors = _migrate_v2_to_v3(
            image, existing_files, existing_dirs, host_abs, host_dirs)
        changed_files = len(host)
        print("MIGRATION: IPSFS v2 -> v3 (one-time format upgrade; all readable files/directories preserved)")
    elif magic == V3_MAGIC:
        temp = image.with_name(f".{image.name}.incremental-{os.getpid()}.tmp")
        try:
            _copy_image_to_temp(image, temp)
            changed_files = _incremental_update_candidate(
                temp, host_abs, host_dirs, prune_project=bool(args.force))
            final_files, final_dirs = load_volume(temp)
            final_guest = host_tree_from_guest(final_files)
            for rel, data in host.items():
                if final_guest.get(rel) != data:
                    raise ValueError(f"final source verification failed: {rel}")
            if "/src" not in final_dirs or "/src/IPSOS" not in final_dirs:
                raise ValueError("final image does not contain /src/IPSOS")
            backup, changed_sectors = _commit_changed_sectors(image, temp, backup_dir)
        finally:
            if temp.exists():
                temp.unlink()
    elif magic == 0:
        # A truly blank volume can be initialized. load_volume() already refused
        # a blank signature over non-zero volume data.
        required_size = (START_LBA + V3_BLOCKS) * SECTOR
        if image.stat().st_size < required_size:
            raise ValueError("image is too small for initial IPSFS v3; run disk-init first")
        temp = image.with_name(f".{image.name}.initial-{os.getpid()}.tmp")
        try:
            _copy_image_to_temp(image, temp)
            all_dirs = set(host_dirs) | set(SYSTEM_ROOT_DIRS) | {"/src"}
            rebuild_v3(temp, host_abs, all_dirs)
            verify_files, verify_dirs = load_volume(temp)
            expected_dirs = _expected_dirs(host_abs, all_dirs)
            if verify_files != host_abs or verify_dirs != expected_dirs:
                raise ValueError("initial IPSFS creation failed full file/directory verification")
            backup, changed_sectors = _commit_changed_sectors(image, temp, backup_dir)
            changed_files = len(host)
        finally:
            if temp.exists():
                temp.unlink()
    else:
        raise ValueError(
            f"unsupported filesystem magic 0x{magic:08x}; refusing to modify image"
        )

    print(f"SYNC TO IMAGE: {len(host)} project files -> /src/IPSOS")
    print(f"UPDATED FILES: {changed_files}")
    print(f"DISK WRITES: {changed_sectors} changed sectors")
    if magic != V3_MAGIC:
        print("NOTE: one-time v2/blank-volume conversion writes the new IPSFS v3 layout within the IPSFS area")
    print("PRESERVED: all existing guest files/directories outside /src/IPSOS, verified")
    print("ROOT CHECK: /src and /src/IPSOS exist")
    if backup is not None:
        print(f"BACKUP: {backup}")

def command_from(args):
    image=Path(args.image).resolve(); project=Path(args.project).resolve()
    guest_files, guest_dirs=load_volume(image)
    guest=host_tree_from_guest(guest_files)
    if not guest:
        raise ValueError("/src/IPSOS is empty in guest image; refusing to alter host source tree")
    host_files, host_dirs=walk_project(project)
    prefix="/src/IPSOS/"
    host={p[len(prefix):]: data for p, data in host_files.items() if p.startswith(prefix)}
    stamp=time.strftime("%Y%m%d-%H%M%S")
    backup=project/".host-sync-backup"/stamp
    changed=0
    for rel,data in guest.items():
        target=project/rel
        old=target.read_bytes() if target.exists() and target.is_file() else None
        if old==data: continue
        if old is not None:
            bp=backup/rel; bp.parent.mkdir(parents=True,exist_ok=True); shutil.copy2(target,bp)
        target.parent.mkdir(parents=True,exist_ok=True); target.write_bytes(data); changed+=1
    # Mirror guest directories on the host, but never delete host-only files or directories.
    guest_rel_dirs=host_dirs_from_guest(guest_dirs)
    created_dirs=0
    for rel in sorted((d for d in guest_rel_dirs if d), key=lambda x:(x.count("/"),x)):
        target=project/rel
        if not target.exists():
            target.mkdir(parents=True,exist_ok=True); created_dirs+=1
    print(f"SYNC FROM IMAGE: wrote {changed} changed guest files; created {created_dirs} directories; removed 0 host files")
    if backup.exists(): print(f"Host changes backed up to: {backup}")
    print("SAFE MODE: host-only files/directories were preserved; use a manual review before pruning.")


def command_repair_dirs(args):
    image = Path(args.image).resolve()
    if not image.exists() or image.stat().st_size < (START_LBA + V3_BLOCKS) * SECTOR:
        raise ValueError(f"image does not contain an IPSFS v3 volume: {image}")
    files, directories = load_volume(image)
    with image.open("rb") as f:
        if read_block(f, 0)[:4] != struct.pack("<I", V3_MAGIC):
            raise ValueError("repair-dirs supports IPSFS v3 only; no automatic volume migration")
    temp = image.with_name(f".{image.name}.repair-{os.getpid()}.tmp")
    try:
        _copy_image_to_temp(image, temp)
        _incremental_update_candidate(temp, {}, set(), prune_project=False)
        backup, sectors = _commit_changed_sectors(image, temp, image.parent / ".ipsos-sync-backups")
    finally:
        if temp.exists():
            temp.unlink()
    print(f"IPSFS DIRECTORY REPAIR: preserved {len(files)} files and existing directories")
    print(f"Changed sectors only: {sectors}; backup: {backup if backup is not None else 'not needed (no changes)'}")

def command_check(args):
    files, directories=load_volume(Path(args.image).resolve())
    guest=host_tree_from_guest(files)
    guest_dirs=host_dirs_from_guest(directories)
    host_abs, host_dirs_abs=walk_project(Path(args.project).resolve())
    prefix="/src/IPSOS/"
    host={p[len(prefix):]:data for p,data in host_abs.items() if p.startswith(prefix)}
    # walk_project() records directories with guest-absolute paths
    # (/src/IPSOS/src/...), while host_tree_from_guest() normalizes guest
    # directories to project-relative paths (src/...). Compare the same form.
    host_dirs=host_dirs_from_guest(host_dirs_abs)
    host_dirs.discard("")
    guest_dirs.discard("")
    diffs=[]
    for p in sorted(set(host)|set(guest)):
        if host.get(p)!=guest.get(p): diffs.append("FILE "+p)
    for p in sorted(host_dirs|guest_dirs):
        if (p in host_dirs)!=(p in guest_dirs): diffs.append("DIR "+p)
    if "/src" not in directories:
        diffs.append("DIR /src")
    if "/src/IPSOS" not in directories:
        diffs.append("DIR /src/IPSOS")
    if diffs:
        print(f"SOURCE TREE DIFF: {len(diffs)} mismatches")
        for p in diffs[:100]: print(" ",p)
        return 1
    print(f"SOURCE TREE MATCH: {len(host)} files, {len(host_dirs)} directories; host and guest /src/IPSOS are identical")
    return 0


def command_inspect(args):
    files, directories = load_volume(Path(args.image).resolve())
    roots = sorted(p for p in directories if p.count("/") == 1 and p != "/")
    print("IPSFS root directories:")
    for path in roots:
        print(f"  {path}/")
    print(f"/src present: {'yes' if '/src' in directories else 'NO'}")
    print(f"/src/IPSOS present: {'yes' if '/src/IPSOS' in directories else 'NO'}")
    print(f"/src/IPSOS/Buildfile present: {'yes' if '/src/IPSOS/Buildfile' in files else 'NO'}")
    print(f"Files: {len(files)}; directories: {len(directories)}")


def main():
    parser=argparse.ArgumentParser(description=__doc__)
    parser.add_argument("mode",choices=("to","from","check","inspect","repair-dirs"))
    parser.add_argument("--image",default="ipsos.img")
    parser.add_argument("--project",default=".")
    parser.add_argument("--force",action="store_true",help="overwrite guest /src/IPSOS even when it differs from host")
    args=parser.parse_args()
    try:
        if args.mode=="to": command_to(args)
        elif args.mode=="from": command_from(args)
        elif args.mode=="repair-dirs": command_repair_dirs(args)
        elif args.mode=="inspect": command_inspect(args)
        else: return command_check(args)
    except Exception as exc:
        print(f"ipsfs_sync: error: {exc}",file=sys.stderr)
        return 2
    return 0

if __name__=="__main__":
    raise SystemExit(main())
