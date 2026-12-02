#!/usr/bin/env python3
"""Build the pinned Mbed TLS 4.1.2 static libraries for IPSOS i386/freestanding."""
from __future__ import annotations
import shutil
import subprocess
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "external/src/mbedtls/4.1.2"
BUILD = ROOT / "build/mbedtls-i386"
OUT = ROOT / "external/lib/i386"
HEADER_OUT = ROOT / "external/include"


def run(command: list[str]) -> None:
    print("$ " + " ".join(command))
    subprocess.run(command, cwd=ROOT, check=True)


def copy_tree_contents(source: Path, destination: Path) -> None:
    destination.mkdir(parents=True, exist_ok=True)
    for item in source.iterdir():
        target = destination / item.name
        if item.is_dir():
            shutil.copytree(item, target, dirs_exist_ok=True)
        else:
            shutil.copy2(item, target)


def stage_headers() -> None:
    main_include = SRC / "include"
    psa_include = SRC / "tf-psa-crypto" / "include"
    builtin_include = SRC / "tf-psa-crypto" / "drivers" / "builtin" / "include"
    for path in (main_include, psa_include, builtin_include):
        if not path.is_dir():
            raise SystemExit(f"Mbed TLS header directory is missing: {path}")
    shutil.rmtree(HEADER_OUT, ignore_errors=True)
    HEADER_OUT.mkdir(parents=True, exist_ok=True)
    copy_tree_contents(main_include, HEADER_OUT)
    copy_tree_contents(psa_include, HEADER_OUT)
    builtin_out = HEADER_OUT / "builtin"
    copy_tree_contents(builtin_include, builtin_out)


def main() -> int:
    if not (SRC / "CMakeLists.txt").is_file():
        raise SystemExit("Mbed TLS sources are missing; run 'make fetch-deps' first")
    cc = shutil.which("gcc")
    cmake = shutil.which("cmake")
    if not cc or not cmake:
        raise SystemExit("gcc and cmake are required to build the IPSOS TLS libraries")
    gcc_include = subprocess.check_output(
        [cc, "-print-file-name=include"], text=True
    ).strip()
    if not gcc_include or gcc_include == "include":
        raise SystemExit("could not locate GCC's freestanding builtin headers")

    cflags = [
        # The current IPSOS task switcher saves x87 state with FNSAVE/FRSTOR,
        # but does not yet preserve XMM/MMX registers. Keep TLS code baseline-i386.
        "-m32", "-Os", "-mno-mmx", "-mno-sse", "-mno-sse2", "-mno-sse3",
        "-mno-aes", "-mno-pclmul", "-ffreestanding", "-fno-stack-protector", "-fno-builtin",
        "-fno-pic", "-fno-pie", "-ffunction-sections", "-fdata-sections",
        "-nostdinc", f"-I{ROOT / 'src/include'}",
        f"-I{ROOT / 'src/tcc/tinycc/include'}",
        f"-I{ROOT / 'src/tcc/tinycc'}",
        f"-I{ROOT / 'external/config'}", f"-isystem{gcc_include}",
        "-U__linux__", "-Ulinux", "-Uunix", "-U__unix", "-U__unix__",
    ]
    run([
        cmake, "-S", str(SRC), "-B", str(BUILD), "-G", "Ninja",
        f"-DCMAKE_C_COMPILER={cc}", f"-DCMAKE_C_FLAGS={' '.join(cflags)}",
        "-DCMAKE_TRY_COMPILE_TARGET_TYPE=STATIC_LIBRARY",
        f"-DMBEDTLS_CONFIG_FILE={ROOT / 'external/config/mbedtls/mbedtls_config.h'}",
        f"-DTF_PSA_CRYPTO_CONFIG_FILE={ROOT / 'external/config/psa/crypto_config.h'}",
        "-DENABLE_PROGRAMS=OFF", "-DENABLE_TESTING=OFF",
        "-DUSE_STATIC_MBEDTLS_LIBRARY=ON", "-DUSE_SHARED_MBEDTLS_LIBRARY=OFF",
        "-DMBEDTLS_FATAL_WARNINGS=OFF", "-DTF_PSA_CRYPTO_FATAL_WARNINGS=OFF",
        "-DLINK_WITH_PTHREAD=OFF",
    ])
    run([cmake, "--build", str(BUILD), "--parallel"])
    OUT.mkdir(parents=True, exist_ok=True)
    for name in ("libmbedtls.a", "libmbedx509.a", "libmbedcrypto.a"):
        source = BUILD / "library" / name
        if not source.is_file() or source.stat().st_size == 0:
            raise SystemExit(f"Mbed TLS build did not produce {source}")
        shutil.copy2(source, OUT / name)
    # Stage only public headers needed by the guest compiler. The complete
    # upstream source tree (tests, docs, C sources) remains host-side and is
    # excluded from FAT32 sync to keep the 64 MiB image usable.
    stage_headers()
    print("Mbed TLS i386 archives and guest headers staged")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
