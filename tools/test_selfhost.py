#!/usr/bin/env python3
"""Compile/link the guest Buildfile with a freshly rebuilt native TCC."""
from __future__ import annotations
import os
import shutil
import struct
import subprocess
import sys
import tempfile
from pathlib import Path

import host_build

ROOT = Path(__file__).resolve().parent.parent
BASE = [
    "-m32", "-O1", "-std=gnu99", "-ffreestanding", "-fno-stack-protector",
    "-fno-pic", "-fno-pie", "-fno-builtin", "-nostdinc", "-DIPSOS_SELFHOST",
]
MAX_OBJECTS = 96
KERNEL_BASE = 0x10000
STUB_BYTES = 0x100
KERNEL_LIMIT = 572 * 1024
RAM_LIMIT = 0x04000000


def run(cmd: list[str], cwd: Path) -> None:
    print("  $ " + " ".join(str(x) for x in cmd))
    subprocess.run(cmd, cwd=cwd, check=True)


def parse_buildfile() -> list[tuple[str, str]]:
    entries=[]
    header_count=0
    for no, raw in enumerate((ROOT / "Buildfile").read_text().splitlines(), 1):
        line=raw.split("#",1)[0].strip()
        if not line: continue
        p=line.split()
        if len(p)!=2 or p[0] not in ("CC","AS","H"):
            raise RuntimeError(f"Buildfile:{no}: invalid line (expected CC, AS or H)")
        src=p[1]
        if src.startswith("/") or ".." in Path(src).parts or not (ROOT/src).is_file():
            raise RuntimeError(f"Buildfile:{no}: invalid/missing source {src}")
        if p[0] == "H":
            header_count += 1
        else:
            entries.append((p[0],src))
    objects=[e for e in entries if e[0] in ("CC","AS")]
    if not objects or len(objects)>MAX_OBJECTS or not header_count or header_count>160:
        raise RuntimeError(f"Buildfile counts out of range: {len(objects)} objects, {header_count} headers")
    return entries


def compile_flags(tcc: Path, src: str, root: Path) -> list[str]:
    flags=list(BASE)
    flags.extend(["-I"+str(root/"src/include"), "-I"+str(root/"src/tcc/tinycc/include"), "-I"+str(root/"src/tcc/tinycc")])
    if src.endswith("/libtcc.c"):
        flags.extend(["-DONE_SOURCE=1", "-DIPSOS", "-DTCC_TARGET_I386", "-DCONFIG_TCC_STATIC",
                      "-DCONFIG_TCC_SEMLOCK=0", "-DCONFIG_TCC_BACKTRACE=0",
                      "-DCONFIG_TCC_BCHECK=0", "-DCONFIG_TCC_PREDEFS=1"])
    if src.endswith("/builtin.c") or src.endswith("/stdatomic.c"):
        flags.append("-U__TINYC__")
    return [str(tcc), *flags]


def parse_elf(path: Path) -> tuple[bytes, int, list[tuple[int, ...]], list[tuple[int, int]], int]:
    data=path.read_bytes()
    if len(data)<52 or data[:4]!=b"\x7fELF": raise RuntimeError("linker output is not ELF")
    ident=data[:16]
    if ident[4]!=1 or ident[5]!=1: raise RuntimeError("expected little-endian ELF32")
    eh=struct.unpack_from("<HHIIIIIHHHHHH",data,16)
    etype,machine,version,entry,phoff,shoff,flags,ehsize,phentsize,phnum,shentsize,shnum,shstrndx=eh
    if etype!=2 or machine!=3 or phentsize!=32 or not phnum or phnum>64:
        raise RuntimeError("ELF header is not a supported i386 executable")
    if phoff+phnum*phentsize>len(data): raise RuntimeError("program header table out of file")
    phdrs=[struct.unpack_from("<IIIIIIII",data,phoff+i*phentsize) for i in range(phnum)]
    loads=[p for p in phdrs if p[0]==1]
    if not loads: raise RuntimeError("ELF has no PT_LOAD segment")
    end=0; entry_ok=False
    for p in loads:
        _typ,off,vaddr,paddr,filesz,memsz,pflags,align=p
        if memsz<filesz or vaddr!=paddr or off+filesz>len(data):
            raise RuntimeError("invalid PT_LOAD segment")
        if vaddr<KERNEL_BASE or vaddr+memsz>RAM_LIMIT:
            raise RuntimeError("PT_LOAD segment outside expected physical RAM")
        if (pflags&1) and vaddr<=entry<vaddr+memsz: entry_ok=True
        end=max(end,vaddr-KERNEL_BASE+filesz)
    if not entry_ok: raise RuntimeError("ELF entry is not in an executable PT_LOAD segment")
    if entry<KERNEL_BASE+STUB_BYTES or entry>=RAM_LIMIT: raise RuntimeError("ELF entry outside kernel image")
    if end>KERNEL_LIMIT: raise RuntimeError(f"flat kernel would exceed BIOS slot: {end} > {KERNEL_LIMIT}")

    if not shoff or shentsize!=40 or not shnum or shstrndx>=shnum or shoff+shnum*40>len(data):
        raise RuntimeError("missing ELF section table")
    shdrs=[struct.unpack_from("<IIIIIIIIII",data,shoff+i*40) for i in range(shnum)]
    strhdr=shdrs[shstrndx]
    names=data[strhdr[4]:strhdr[4]+strhdr[5]]
    bss=None; zero_ranges=[]
    for sh in shdrs:
        nameoff,stype,sflags,addr,off,size,link,info,align,entsize=sh
        name_end=names.find(b"\0",nameoff) if nameoff<len(names) else -1
        name=names[nameoff:name_end].decode("ascii","replace") if name_end>=0 else ""
        if name==".bss": bss=(stype,sflags,addr,size)
        if stype==8 and (sflags&2) and size:
            if addr<KERNEL_BASE+STUB_BYTES or addr+size>RAM_LIMIT or len(zero_ranges)>=16:
                raise RuntimeError("allocated NOBITS section is outside supported range")
            zero_ranges.append((addr,size))
    if not bss or bss[0]!=8 or not (bss[1]&2) or bss[2]<0x100000 or bss[2]+bss[3]>RAM_LIMIT:
        raise RuntimeError(f".bss placement invalid: {bss}")
    print(f"ELF32 OK: entry=0x{entry:08x}, flat_size={end} bytes, .bss=0x{bss[2]:08x}+0x{bss[3]:x}")
    return data, entry, loads, zero_ranges, end


def test_flat_image(elf: Path, output: Path) -> None:
    data, entry, loads, zero_ranges, image_size=parse_elf(elf)
    image=bytearray(image_size)
    for _typ,off,vaddr,paddr,filesz,memsz,pflags,align in loads:
        if filesz:
            dst=vaddr-KERNEL_BASE
            image[dst:dst+filesz]=data[off:off+filesz]

    # Mirror src/apps/make/elf_image.c: clear allocated NOBITS ranges, then jump to ELF entry.
    p=0
    image[p]=0xFC; p+=1                    # cld
    image[p:p+2]=b"\x31\xC0"; p+=2     # xor eax,eax
    for address,size in zero_ranges:
        image[p]=0xBF; p+=1                # mov edi,imm32
        struct.pack_into("<I",image,p,address); p+=4
        image[p]=0xB9; p+=1                # mov ecx,imm32
        struct.pack_into("<I",image,p,size); p+=4
        image[p:p+2]=b"\xF3\xAA"; p+=2 # rep stosb
    image[p]=0xE9; p+=1                   # jmp rel32
    displacement=(entry-(KERNEL_BASE+p+4)) & 0xFFFFFFFF
    struct.pack_into("<I",image,p,displacement); p+=4
    if p>STUB_BYTES: raise RuntimeError(f"startup stub too large: {p} bytes")
    if len(image)>KERNEL_LIMIT: raise RuntimeError("flat image exceeds boot sector read slot")
    output.write_bytes(image)
    if output.stat().st_size != image_size or image[0:3] != b"\xFC\x31\xC0":
        raise RuntimeError("flat kernel image verification failed")
    print(f"FLAT IMAGE OK: {output.stat().st_size} bytes (572 KiB slot), startup stub={p} bytes")


def main() -> int:
    entries=parse_buildfile()
    compile_entries=[e for e in entries if e[0] in ("CC","AS")]
    with tempfile.TemporaryDirectory(prefix="ipsos-selfhost-") as temp_name:
        temp=Path(temp_name)
        tccdir=temp/"tcc"
        shutil.copytree(ROOT/"src/tcc/tinycc",tccdir,ignore=shutil.ignore_patterns("__pycache__"))
        # Force a genuinely clean rebuild; do not rely on cached host .o/.a/tcc files.
        for artifact in list(tccdir.glob("*.o")) + list(tccdir.glob("*.a")) + [tccdir/"tcc"]:
            if artifact.exists(): artifact.unlink()
        print("REBUILDING TCC from the project's own sources (clean host artifacts)")
        run(["make","-j4","tcc"],tccdir)
        tcc=tccdir/"tcc"
        objdir=temp/"obj"; objdir.mkdir()
        objects=[]
        print(f"SELF-HOST TEST: compiling {len(compile_entries)} Buildfile entries")
        for i,(kind,src) in enumerate(compile_entries):
            obj=objdir/f"{i:02d}.o"
            if kind=="CC":
                cmd=compile_flags(tcc,src,ROOT)+["-c",str(ROOT/src),"-o",str(obj)]
            else:
                cmd=[str(tcc),"-m32","-c",str(ROOT/src),"-o",str(obj)]
            print(f"  {kind:2s} {src}")
            run(cmd,ROOT)
            objects.append(obj)
        elf=temp/"kernel.new.elf"
        print("SELF-HOST TEST: linking all objects with the embedded TCC ELF linker")
        cmd=[str(tcc),"-m32","-nostdlib","-static","-fno-pic","-fno-pie",
             "-Wl,-nostdlib","-Wl,-e,_start","-Wl,-Ttext=0x10100",
             "-Wl,-Tbss=0x00100000",*[str(o) for o in objects],"-o",str(elf)]
        run(cmd,ROOT)
        flat=temp/"kernel.new.bin"
        test_flat_image(elf,flat)

        # Exercise the separate host-build path against the very same ELF.
        # Host objcopy produces only the payload; host_build must prepend the
        # BIOS E9 trampoline that boot.asm expects at physical 0x10000.
        host_payload=temp/"kernel.host.payload.bin"
        host_flat=temp/"kernel.host.bin"
        run(["objcopy","-O","binary",str(elf),str(host_payload)],ROOT)
        host_build.wrap_kernel_payload(elf,host_payload,host_flat)
        host_data=host_flat.read_bytes()
        elf_data=elf.read_bytes()
        entry=struct.unpack_from("<I",elf_data,24)[0]
        if len(host_data)<0x100+host_payload.stat().st_size or host_data[0]!=0xE9:
            raise RuntimeError("host flat kernel is missing the BIOS entry trampoline")
        displacement=struct.unpack_from("<i",host_data,1)[0]
        if KERNEL_BASE+5+displacement!=entry:
            raise RuntimeError("host BIOS trampoline does not jump to ELF e_entry")
        if host_data[0x100:]!=host_payload.read_bytes():
            raise RuntimeError("host BIOS payload is not placed at physical 0x10100")
        print(f"HOST BIOS IMAGE OK: entry trampoline -> 0x{entry:08x}, size={len(host_data)} bytes")
    print("SELF-HOST TEST PASSED: every C/GAS source compiled, linked and converted by TCC")
    return 0

if __name__=="__main__":
    try: raise SystemExit(main())
    except (OSError, subprocess.CalledProcessError, RuntimeError) as exc:
        print(f"test_selfhost: FAILED: {exc}",file=sys.stderr)
        raise SystemExit(1)
