#!/usr/bin/env python3
"""Compile and link the standalone 32-bit Browser ELF against kernel API stubs."""
from __future__ import annotations
import os
import shutil
import subprocess
import tempfile
from pathlib import Path

import host_build

ROOT = Path(__file__).resolve().parent.parent
CC = os.environ.get("HOST_CC", "cc")
LD = os.environ.get("HOST_LD", "ld")
SOURCES = [
    "src/apps/browser/browser_app.c",
    "src/apps/browser/browser_engine.c",
    "src/apps/browser/browser_js.c",
    "src/apps/net/tls_client.c",
    "src/apps/net/http_client.c",
    "tools/browser_link_test_stubs.c",
]
FLAGS = [
    "-m32", "-Os", "-std=gnu99", "-ffreestanding", "-nostdlib",
    "-nostartfiles", "-nodefaultlibs", "-fno-stack-protector",
    "-fno-pic", "-fno-pie", "-fno-builtin", "-fno-asynchronous-unwind-tables",
    "-fno-unwind-tables", "-nostdinc",
    "-DIPSOS_SELFHOST", "-I./src", "-I./src/include",
    "-I./src/tcc/tinycc/include", "-I./src/tcc/tinycc",
    "-I./external/config", "-I./external/include",
    "-I./external/include/builtin", "-Wall", "-Wextra", "-Werror",
]


def run(command: list[str]) -> None:
    print("  $ " + " ".join(command))
    subprocess.run(command, cwd=ROOT, check=True)


def main() -> int:
    with tempfile.TemporaryDirectory(prefix="ipsos-browser-link-") as temp_name:
        temp = Path(temp_name)
        objects: list[str] = []
        for index, source in enumerate(SOURCES):
            output = temp / f"{index:02d}.o"
            run([CC, *FLAGS, "-c", source, "-o", str(output)])
            objects.append(str(output))
        executable = temp / "browser.elf"
        run([LD, "-m", "elf_i386", "-static", "--no-undefined", "--build-id=none",
             "-T", "browser.ld", *objects, "-L", "external/lib/i386",
             "--start-group", "-lmbedtls", "-lmbedx509", "-lmbedcrypto",
             "--end-group", "-o", str(executable)])
        host_build.validate_browser_elf(executable)
    print("BROWSER ELF LINK TEST PASSED: all kernel API references resolved")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, subprocess.CalledProcessError, RuntimeError) as exc:
        print(f"test_browser_link: FAILED: {exc}", file=__import__("sys").stderr)
        raise SystemExit(1)
