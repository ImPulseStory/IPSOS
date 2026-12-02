#!/usr/bin/env python3
"""Exercise the vendored TinyCC static linker with the IPSOS TLS app inputs."""
from __future__ import annotations

import os
import struct
import subprocess
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
TCC = Path(os.environ.get("IPSOS_HOST_TCC", ROOT / "src/tcc/tinycc/tcc"))

COMMON = [
    "-m32", "-Os", "-std=gnu99", "-ffreestanding",
    "-fno-stack-protector", "-fno-pic", "-fno-pie", "-fno-builtin",
    "-nostdinc", "-nostdlib", "-static", "-Wl,-nostdlib",
    "-Wl,-e,main", "-Wl,-Ttext=00c00000",
    "-I./src", "-I./src/include", "-I./src/tcc/tinycc/include",
    "-I./src/tcc/tinycc", "-I./external/config", "-I./external/include",
    "-I./external/include/builtin",
]
LIBS = ["-L./external/lib/i386", "-lmbedtls", "-lmbedx509", "-lmbedcrypto"]
STUBS = ["tools/browser_link_test_stubs.c"]
APPS = {
    "browser": [
        "src/apps/browser/browser_app.c",
        "src/apps/browser/browser_engine.c",
        "src/apps/browser/browser_js.c",
        "src/apps/net/tls_client.c",
        "src/apps/net/http_client.c",
    ],
    "get": [
        "src/apps/get/get_app.c",
        "src/apps/get/http_response.c",
        "src/apps/net/tls_client.c",
        "src/apps/net/http_client.c",
    ],
}


def ensure_tcc() -> None:
    if TCC.is_file():
        return
    subprocess.run(["make", "-C", "src/tcc/tinycc", "tcc"], cwd=ROOT, check=True)
    if not TCC.is_file():
        raise RuntimeError(f"TinyCC executable was not produced: {TCC}")


def check_elf(path: Path, label: str) -> None:
    data = path.read_bytes()
    if len(data) < 52 or data[:4] != b"\x7fELF":
        raise RuntimeError(f"{label}: TinyCC did not produce an ELF file")
    if data[4] != 1 or data[5] != 1:
        raise RuntimeError(f"{label}: expected a 32-bit little-endian ELF")
    machine = struct.unpack_from("<H", data, 18)[0]
    if machine != 3:
        raise RuntimeError(f"{label}: expected EM_386, got {machine}")
    if len(data) > 1024 * 1024:
        raise RuntimeError(f"{label}: ELF exceeds the guest 1 MiB loader limit")
    print(f"TCC {label} link PASS: {len(data):,} bytes (i386 ELF32, <= 1 MiB)")


def main() -> int:
    ensure_tcc()
    with tempfile.TemporaryDirectory(prefix="ipsos-tcc-tls-") as temp_name:
        temp = Path(temp_name)
        for name, sources in APPS.items():
            output = temp / f"{name}.elf"
            command = [str(TCC), *COMMON, *sources, *STUBS, *LIBS, "-o", str(output)]
            print("  $ " + " ".join(command))
            subprocess.run(command, cwd=ROOT, check=True)
            check_elf(output, name)
    print("TCC TLS APP LINK TESTS PASSED")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, subprocess.CalledProcessError, RuntimeError) as exc:
        print(f"test_tcc_tls_link: FAILED: {exc}", file=__import__("sys").stderr)
        raise SystemExit(1)
