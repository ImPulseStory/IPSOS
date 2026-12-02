#!/usr/bin/env python3
"""Host-side build/staging for the exact source list in Buildfile.

The guest IPSOS `make` reads the same Buildfile and compiles the same source
files with its embedded TCC. The host uses i686-elf-gcc for a reference build.
"""
from __future__ import annotations
import argparse
import os
import shutil
import struct
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BUILD = ROOT / "build" / "host"
OBJDIR = BUILD / "obj"
BIN = ROOT / "bin"
SECTOR = 512
KERNEL_SECTORS = 1144
KERNEL_LIMIT = KERNEL_SECTORS * SECTOR
KERNEL_LOAD_BASE = 0x00010000
KERNEL_PAYLOAD_BASE = KERNEL_LOAD_BASE + 0x100
IMAGE_BYTES = 64 * 1024 * 1024

TLS_INCLUDE_FLAGS = [
    "-I./external/config",
    "-I./external/include",
    "-I./external/include/builtin",
]
TLS_LINK_FLAGS = ["-L./external/lib/i386", "-lmbedtls", "-lmbedx509", "-lmbedcrypto"]
TLS_ARCHIVES = [ROOT / "external" / "lib" / "i386" / name for name in
                ("libmbedtls.a", "libmbedx509.a", "libmbedcrypto.a")]

def require_tls_archives() -> None:
    missing = [str(path.relative_to(ROOT)) for path in TLS_ARCHIVES if not path.is_file()]
    if missing:
        raise RuntimeError("Mbed TLS i386 archives are missing; run 'make tls-lib': " + ", ".join(missing))

COMMON = [
    "-m32", "-std=gnu99", "-g", "-ffreestanding", "-nostdlib",
    "-nostartfiles", "-nodefaultlibs", "-fno-stack-protector",
    "-fno-pic", "-fno-pie", "-fno-builtin", "-DIPSOS_SELFHOST",
    "-I./src", "-I./src/include", "-Wall", "-Wno-unused-parameter",
]
TCC_COMMON = [
    "-Os", "-fno-asynchronous-unwind-tables", "-fno-unwind-tables",
    "-nostdinc", "-I./src/tcc/tinycc", "-I./src/tcc/tinycc/include",
]
TCC_DEFINES = [
    "-DONE_SOURCE=1", "-DIPSOS", "-DTCC_TARGET_I386", "-DCONFIG_TCC_STATIC",
    "-DCONFIG_TCC_SEMLOCK=0", "-DCONFIG_TCC_BACKTRACE=0",
    "-DCONFIG_TCC_BCHECK=0", "-DCONFIG_TCC_PREDEFS=1",
]


def run(cmd: list[str], cwd: Path = ROOT) -> None:
    print("  $ " + " ".join(str(x) for x in cmd))
    subprocess.run(cmd, cwd=cwd, check=True)


def parse_buildfile() -> list[tuple[str, str]]:
    entries: list[tuple[str, str]] = []
    header_count = 0
    path = ROOT / "Buildfile"
    if not path.is_file():
        raise RuntimeError("Buildfile is missing")
    for lineno, raw in enumerate(path.read_text(encoding="utf-8").splitlines(), 1):
        line = raw.split("#", 1)[0].strip()
        if not line:
            continue
        parts = line.split()
        if len(parts) != 2 or parts[0] not in {"CC", "AS", "H"}:
            raise RuntimeError(f"Buildfile:{lineno}: expected 'CC source.c', 'AS source.S' or 'H header.h'")
        src = parts[1]
        if src.startswith("/") or ".." in Path(src).parts:
            raise RuntimeError(f"Buildfile:{lineno}: unsafe source path {src}")
        if not (ROOT / src).is_file():
            raise RuntimeError(f"Buildfile:{lineno}: source not found: {src}")
        if parts[0] == "H":
            header_count += 1
        else:
            entries.append((parts[0], src))
    compile_entries = [e for e in entries if e[0] in {"CC", "AS"}]
    if not compile_entries or len(compile_entries) > 96 or not header_count or header_count > 160:
        raise RuntimeError(f"Buildfile counts out of range: {len(compile_entries)} objects, {header_count} headers")
    return entries


def compile_flags(src: str) -> list[str]:
    flags = list(COMMON)
    if src in {"src/libs/libc.c", "src/libs/stdio.c", "src/libs/tcc_sys.c"}:
        flags.append("-nostdinc")
    if src.startswith("src/tcc/tinycc/"):
        flags.extend(TCC_COMMON)
        if src.endswith("/libtcc.c"):
            flags.extend(TCC_DEFINES)
    if src == "src/tcc/tcc_port.c":
        flags.extend(TCC_COMMON)
    if src.startswith("src/apps/make/") or src.startswith("src/drivers/") or src.startswith("src/apps/IPDesktop/") or src == "src/apps/terminal/terminal.c":
        flags.append("-O2")
    return flags


def wrap_kernel_payload(elf_path: Path, payload_path: Path, output_path: Path) -> None:
    """Prepend the BIOS trampoline expected by src/boot/boot.asm.

    The payload is linked at 0x10100 and loaded at file offset 0x100. The
    trampoline itself is loaded at 0x10000 and jumps to the ELF entry point.
    This deliberately mirrors src/apps/make/elf_image.c.
    """
    elf = elf_path.read_bytes()
    payload = payload_path.read_bytes()
    if len(elf) < 52 or elf[:4] != b"\x7fELF" or elf[4] != 1 or elf[5] != 1:
        raise RuntimeError("kernel.elf is not a little-endian ELF32 image")
    e_type, machine = struct.unpack_from("<HH", elf, 16)
    entry = struct.unpack_from("<I", elf, 24)[0]
    phoff = struct.unpack_from("<I", elf, 28)[0]
    phentsize, phnum = struct.unpack_from("<HH", elf, 42)
    if e_type != 2 or machine != 3:
        raise RuntimeError("kernel.elf must be an ELF32/i386 executable")
    if phentsize != 32 or phnum == 0 or phnum > 64 or phoff + phentsize * phnum > len(elf):
        raise RuntimeError("kernel.elf has an invalid ELF32 program-header table")
    if not payload:
        raise RuntimeError("objcopy produced an empty kernel payload")

    entry_is_executable = False
    load_segments = 0
    for index in range(phnum):
        p_type, p_offset, p_vaddr, p_paddr, p_filesz, p_memsz, p_flags, _p_align = struct.unpack_from(
            "<IIIIIIII", elf, phoff + index * phentsize
        )
        if p_type != 1:  # PT_LOAD
            continue
        load_segments += 1
        if (p_memsz < p_filesz or p_vaddr != p_paddr or
                p_vaddr < KERNEL_PAYLOAD_BASE or p_vaddr + p_memsz > 0x04000000 or
                p_offset + p_filesz > len(elf)):
            raise RuntimeError(
                f"PT_LOAD[{index}] is not a valid identity-mapped kernel segment "
                f"(vaddr=0x{p_vaddr:08x}, paddr=0x{p_paddr:08x})"
            )
        if (p_flags & 1) and p_vaddr <= entry < p_vaddr + p_filesz:
            entry_is_executable = True
    if not load_segments or not entry_is_executable:
        raise RuntimeError("ELF entry is not inside a file-backed executable PT_LOAD segment")
    if entry < KERNEL_PAYLOAD_BASE or entry >= KERNEL_PAYLOAD_BASE + len(payload):
        raise RuntimeError(f"ELF entry 0x{entry:08x} is outside the file-backed BIOS payload")
    total_size = 0x100 + len(payload)
    if total_size > KERNEL_LIMIT:
        raise RuntimeError(f"kernel image size {total_size} exceeds BIOS loader limit {KERNEL_LIMIT}")

    image = bytearray(total_size)
    image[0] = 0xE9  # JMP rel32 from physical 0x10000 to ELF e_entry.
    displacement = entry - (KERNEL_LOAD_BASE + 5)
    struct.pack_into("<I", image, 1, displacement & 0xFFFFFFFF)
    image[0x100:] = payload

    # Verify the trampoline resolves to the exact ELF entry before writing.
    encoded = struct.unpack_from("<I", image, 1)[0]
    signed = encoded if encoded < 0x80000000 else encoded - 0x100000000
    target = KERNEL_LOAD_BASE + 5 + signed
    if target != entry:
        raise RuntimeError("BIOS trampoline target does not match ELF entry")
    output_path.write_bytes(image)
    print(f"BIOS TRAMPOLINE: 0x{KERNEL_LOAD_BASE:08x} -> ELF entry 0x{entry:08x}; payload at 0x{KERNEL_PAYLOAD_BASE:08x}")


def build(cc: str, ld: str, objcopy: str, nasm: str) -> None:
    entries = parse_buildfile()
    if BUILD.exists():
        shutil.rmtree(BUILD)
    OBJDIR.mkdir(parents=True, exist_ok=True)
    BIN.mkdir(parents=True, exist_ok=True)
    objects: list[Path] = []

    compile_entries = [(kind, src) for kind, src in entries if kind in {"CC", "AS"}]
    print(f"HOST BUILD: {len(compile_entries)} compile entries from shared Buildfile")
    for index, (kind, src) in enumerate(compile_entries):
        obj = OBJDIR / f"{index:02d}.o"
        if kind == "CC":
            cmd = [cc, *compile_flags(src), "-c", src, "-o", str(obj.relative_to(ROOT))]
        else:
            cmd = [cc, "-m32", "-g", "-ffreestanding", "-fno-pic", "-fno-pie",
                   "-x", "assembler-with-cpp", "-c", src, "-o", str(obj.relative_to(ROOT))]
        print(f"  {kind:2s} {src}")
        run(cmd)
        objects.append(obj)

    complete = ROOT / "build" / "completeKernel.o"
    run([ld, "-m", "elf_i386", "-r", "-g", *[str(p.relative_to(ROOT)) for p in objects],
         "-o", str(complete.relative_to(ROOT))])
    kernel_elf = BIN / "kernel.elf"
    run([cc, "-m32", "-nostdlib", "-nostartfiles", "-nodefaultlibs",
         "-Wl,--build-id=none", "-T", "linkerScript.ld",
         str(complete.relative_to(ROOT)), "-lgcc", "-o", str(kernel_elf.relative_to(ROOT))])
    # objcopy emits the ELF payload beginning at 0x10100. BIOS always jumps
    # to 0x10000, so prepend the same 0x100-byte E9 trampoline used by the
    # in-guest TCC ELF converter (src/apps/make/elf_image.c). Without this,
    # the CPU starts executing whichever function happens to be first in
    # .text instead of ELF e_entry.
    kernel_payload = BIN / "kernel.payload.bin"
    kernel_bin = BIN / "kernel.bin"
    run([objcopy, "-O", "binary", str(kernel_elf.relative_to(ROOT)),
         str(kernel_payload.relative_to(ROOT))])
    wrap_kernel_payload(kernel_elf, kernel_payload, kernel_bin)
    size = kernel_bin.stat().st_size
    if size <= 0 or size > KERNEL_LIMIT:
        raise RuntimeError(f"kernel.bin size {size} exceeds BIOS loader limit {KERNEL_LIMIT}")
    boot = BIN / "boot.bin"
    run([nasm, "-f", "bin", "src/boot/boot.asm", "-o", str(boot.relative_to(ROOT))])
    if boot.stat().st_size != SECTOR:
        raise RuntimeError(f"boot sector must be exactly {SECTOR} bytes; got {boot.stat().st_size}")
    print(f"HOST BUILD OK: kernel.bin={size} bytes, ELF32/i386")


def validate_browser_elf(path: Path) -> None:
    data = path.read_bytes()
    if len(data) < 52 or data[:4] != b"\x7fELF" or data[4] != 1 or data[5] != 1:
        raise RuntimeError("application output is not a little-endian ELF32 image")
    e_type, machine = struct.unpack_from("<HH", data, 16)
    entry = struct.unpack_from("<I", data, 24)[0]
    phoff = struct.unpack_from("<I", data, 28)[0]
    phentsize, phnum = struct.unpack_from("<HH", data, 42)
    if e_type != 2 or machine != 3 or phentsize != 32 or not phnum or phnum > 64:
        raise RuntimeError("application output is not a supported ELF32/i386 executable")
    if phoff + phentsize * phnum > len(data):
        raise RuntimeError("application program-header table is out of file")
    entry_ok = False
    load_count = 0
    for i in range(phnum):
        p_type, p_offset, vaddr, paddr, filesz, memsz, flags, _align = struct.unpack_from(
            "<IIIIIIII", data, phoff + i * phentsize
        )
        if p_type != 1:
            continue
        load_count += 1
        if (filesz > memsz or p_offset + filesz > len(data) or
                vaddr < 0x00C00000 or vaddr + memsz > 0x00F00000 or paddr != vaddr):
            raise RuntimeError(f"application PT_LOAD[{i}] is outside exec_elf's load window")
        if (flags & 1) and vaddr <= entry < vaddr + memsz:
            entry_ok = True
    if not load_count or not entry_ok:
        raise RuntimeError("application ELF entry is not inside an executable load segment")
    # exec.c reads one bounded 1 MiB ELF file buffer; loaded segments must
    # still fit the independent 0x00C00000..0x00F00000 execution window.
    if len(data) > 1024 * 1024:
        raise RuntimeError(f"application ELF is too large for exec_elf: {len(data)} > {1024 * 1024}")
    print(f"ELF32 APP OK: entry=0x{entry:08x}, file={len(data)} bytes")


def build_browser(cc: str) -> None:
    if not (BIN / "kernel.elf").is_file():
        raise RuntimeError("kernel.elf is missing; run 'make build' first")
    browser_dir = ROOT / "build" / "browser"
    browser_dir.mkdir(parents=True, exist_ok=True)
    require_tls_archives()
    sources = [
        "src/apps/browser/browser_app.c",
        "src/apps/browser/browser_engine.c",
        "src/apps/browser/browser_js.c",
        "src/apps/net/http_client.c",
        "src/apps/net/tls_client.c",
    ]
    flags = [
        "-m32", "-Os", "-std=gnu99", "-ffreestanding", "-nostdlib",
        "-nostartfiles", "-nodefaultlibs", "-fno-stack-protector",
        "-fno-pic", "-fno-pie", "-fno-builtin", "-fno-asynchronous-unwind-tables",
        "-fno-unwind-tables", "-nostdinc",
        "-DIPSOS_SELFHOST", "-I./src", "-I./src/include",
        "-I./src/tcc/tinycc/include", "-I./src/tcc/tinycc",
        *TLS_INCLUDE_FLAGS,
        "-Wall", "-Wextra", "-Werror",
    ]
    objects: list[Path] = []
    print(f"BROWSER BUILD: {len(sources)} standalone C sources")
    for i, src in enumerate(sources):
        obj = browser_dir / f"{i:02d}.o"
        run([cc, *flags, "-c", src, "-o", str(obj.relative_to(ROOT))])
        objects.append(obj)
    output = BIN / "browser.elf"
    run([cc, "-m32", "-nostdlib", "-nostartfiles", "-nodefaultlibs",
         "-Wl,--build-id=none", "-Wl,-T,browser.ld",
         "-Wl,--just-symbols=bin/kernel.elf",
         *[str(obj.relative_to(ROOT)) for obj in objects], "-Wl,--start-group",
         *TLS_LINK_FLAGS, "-Wl,--end-group", "-lgcc", "-o",
         str(output.relative_to(ROOT))])
    validate_browser_elf(output)


def build_get(cc: str) -> None:
    if not (BIN / "kernel.elf").is_file():
        raise RuntimeError("kernel.elf is missing; run 'make build' first")
    get_dir = ROOT / "build" / "get"
    get_dir.mkdir(parents=True, exist_ok=True)
    require_tls_archives()
    sources = ["src/apps/get/get_app.c", "src/apps/get/http_response.c",
               "src/apps/net/http_client.c", "src/apps/net/tls_client.c"]
    flags = [
        "-m32", "-Os", "-std=gnu99", "-ffreestanding", "-nostdlib",
        "-nostartfiles", "-nodefaultlibs", "-fno-stack-protector",
        "-fno-pic", "-fno-pie", "-fno-builtin", "-fno-asynchronous-unwind-tables",
        "-fno-unwind-tables", "-nostdinc", "-DIPSOS_SELFHOST",
        "-I./src", "-I./src/include", "-I./src/tcc/tinycc/include",
        "-I./src/tcc/tinycc", *TLS_INCLUDE_FLAGS,
        "-Wall", "-Wextra", "-Werror",
    ]
    objects: list[Path] = []
    print(f"GET BUILD: {len(sources)} standalone C sources")
    for i, src in enumerate(sources):
        obj = get_dir / f"{i:02d}.o"
        run([cc, *flags, "-c", src, "-o", str(obj.relative_to(ROOT))])
        objects.append(obj)
    output = BIN / "get.elf"
    run([cc, "-m32", "-nostdlib", "-nostartfiles", "-nodefaultlibs",
         "-Wl,--build-id=none", "-Wl,-T,get.ld",
         "-Wl,--just-symbols=bin/kernel.elf",
         *[str(obj.relative_to(ROOT)) for obj in objects], "-Wl,--start-group",
         *TLS_LINK_FLAGS, "-Wl,--end-group", "-lgcc", "-o",
         str(output.relative_to(ROOT))])
    validate_browser_elf(output)


def build_imgview(cc: str) -> None:
    if not (BIN / "kernel.elf").is_file():
        raise RuntimeError("kernel.elf is missing; run 'make build' first")
    app_dir = ROOT / "build" / "imgview"
    app_dir.mkdir(parents=True, exist_ok=True)
    sources = [
        "src/apps/imgview/imgview.c",
        "src/apps/imgview/stb_image_impl.c",
    ]
    flags = [
        "-m32", "-Os", "-std=gnu99", "-ffreestanding", "-nostdlib",
        "-nostartfiles", "-nodefaultlibs", "-fno-stack-protector",
        "-fno-pic", "-fno-pie", "-fno-builtin", "-fno-asynchronous-unwind-tables",
        "-fno-unwind-tables", "-nostdinc", "-DIPSOS_SELFHOST",
        "-I./src", "-I./src/include", "-I./src/tcc/tinycc/include",
        "-I./src/tcc/tinycc", "-I./external/src/stb",
        "-Wall", "-Wextra", "-Werror",
    ]
    objects: list[Path] = []
    print(f"IMGVIEW BUILD: {len(sources)} standalone C sources (PNG/JPEG)")
    for i, src in enumerate(sources):
        obj = app_dir / f"{i:02d}.o"
        run([cc, *flags, "-c", src, "-o", str(obj.relative_to(ROOT))])
        objects.append(obj)
    output = BIN / "imgview.elf"
    run([cc, "-m32", "-nostdlib", "-nostartfiles", "-nodefaultlibs",
         "-Wl,--build-id=none", "-Wl,-T,browser.ld",
         "-Wl,--just-symbols=bin/kernel.elf",
         *[str(obj.relative_to(ROOT)) for obj in objects], "-lgcc", "-o",
         str(output.relative_to(ROOT))])
    validate_browser_elf(output)


def stage_image(image_path: Path, force_kernel: bool = False) -> None:
    boot = BIN / "boot.bin"
    kernel = BIN / "kernel.bin"
    if not boot.is_file() or not kernel.is_file():
        raise RuntimeError("run 'make build' before staging the image")
    boot_data = boot.read_bytes()
    kernel_data = kernel.read_bytes()
    if len(boot_data) != SECTOR or not 0 < len(kernel_data) <= KERNEL_LIMIT:
        raise RuntimeError("invalid boot/kernel artifact size")
    image_path.parent.mkdir(parents=True, exist_ok=True)
    existed = image_path.exists()
    mode = "r+b" if existed else "w+b"
    with image_path.open(mode) as f:
        if not existed or image_path.stat().st_size < IMAGE_BYTES:
            f.truncate(IMAGE_BYTES)
        # FAT32 uses the MBR partition table at bytes 446..509.  Preserve it
        # while installing the IPSOS BIOS boot code in bytes 0..445.
        f.seek(0)
        existing_mbr = f.read(SECTOR)
        preserve_partition_table = (
            len(existing_mbr) == SECTOR and existing_mbr[510:512] == b"\x55\xAA" and
            any(existing_mbr[446 + i * 16 + 4] in (0x0B, 0x0C, 0x1B, 0x1C) for i in range(4))
        )
        f.seek(0)
        if preserve_partition_table:
            staged_mbr = bytearray(boot_data)
            staged_mbr[446:510] = existing_mbr[446:510]
            staged_mbr[510:512] = b"\x55\xAA"
            f.write(staged_mbr)
        else:
            f.write(boot_data)
        f.seek(SECTOR)
        active = f.read(KERNEL_LIMIT)
        install_kernel = force_kernel or len(active) != KERNEL_LIMIT or not any(active)
        if install_kernel:
            f.seek(SECTOR)
            padded = kernel_data.ljust(KERNEL_LIMIT, b"\0")
            f.write(padded)
        f.flush()
        os.fsync(f.fileno())
    if install_kernel:
        print(f"HOST KERNEL INSTALLED: {image_path} ({KERNEL_SECTORS} sectors)")
    else:
        print(f"GUEST KERNEL PRESERVED: {image_path}; use `make host-install` to replace it")
    print("FAT32 partition and user data preserved")


def main() -> int:
    p = argparse.ArgumentParser()
    sub = p.add_subparsers(dest="command", required=True)
    b = sub.add_parser("build")
    b.add_argument("--cc", default=os.environ.get("CC", "i686-elf-gcc"))
    b.add_argument("--ld", default=os.environ.get("LD", "i686-elf-ld"))
    b.add_argument("--objcopy", default=os.environ.get("OBJCOPY", "i686-elf-objcopy"))
    b.add_argument("--nasm", default=os.environ.get("NASM", "nasm"))
    app = sub.add_parser("browser")
    app.add_argument("--cc", default=os.environ.get("CC", "i686-elf-gcc"))
    get_app = sub.add_parser("get")
    get_app.add_argument("--cc", default=os.environ.get("CC", "i686-elf-gcc"))
    imgview_app = sub.add_parser("imgview")
    imgview_app.add_argument("--cc", default=os.environ.get("CC", "i686-elf-gcc"))
    s = sub.add_parser("stage-image")
    s.add_argument("--image", default="ipsos.img")
    s.add_argument("--force-kernel", action="store_true", help="replace the active kernel slot")
    args = p.parse_args()
    try:
        if args.command == "build":
            build(args.cc, args.ld, args.objcopy, args.nasm)
        elif args.command == "browser":
            build_browser(args.cc)
        elif args.command == "get":
            build_get(args.cc)
        elif args.command == "imgview":
            build_imgview(args.cc)
        else:
            stage_image((ROOT / args.image).resolve(), force_kernel=args.force_kernel)
    except (OSError, subprocess.CalledProcessError, RuntimeError) as exc:
        print(f"host_build: ERROR: {exc}", file=sys.stderr)
        return 1
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
