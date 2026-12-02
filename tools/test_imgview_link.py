#!/usr/bin/env python3
"""Compile/link the standalone image viewer against the kernel API surface."""
from __future__ import annotations
import os
import subprocess
import tempfile
from pathlib import Path

import host_build

ROOT = Path(__file__).resolve().parent.parent
CC = os.environ.get("HOST_CC", "cc")
LD = os.environ.get("HOST_LD", "ld")
SOURCES = [
    "src/apps/imgview/imgview.c",
    "src/apps/imgview/stb_image_impl.c",
    "tools/imgview_link_test_stubs.c",
]
FLAGS = [
    "-m32", "-Os", "-std=gnu99", "-ffreestanding", "-nostdlib",
    "-nostartfiles", "-nodefaultlibs", "-fno-stack-protector",
    "-fno-pic", "-fno-pie", "-fno-builtin", "-fno-asynchronous-unwind-tables",
    "-fno-unwind-tables", "-nostdinc", "-DIPSOS_SELFHOST",
    "-I./src", "-I./src/include", "-I./src/tcc/tinycc/include",
    "-I./src/tcc/tinycc", "-I./external/src/stb",
    "-Wall", "-Wextra", "-Werror",
]


def main() -> int:
    # The in-guest TCC linker resolves kernel APIs through this registry;
    # also validate the image-drawing API is exported there.
    tcc_port = (ROOT / "src/tcc/tcc_port.c").read_text(encoding="utf-8")
    if "TCC_SYMBOL(window_draw_image);" not in tcc_port:
        raise RuntimeError("window_draw_image is missing from the in-guest TCC API registry")
    with tempfile.TemporaryDirectory(prefix="ipsos-imgview-link-") as temp_name:
        temp = Path(temp_name)
        objects: list[str] = []
        for index, source in enumerate(SOURCES):
            output = temp / f"{index:02d}.o"
            command = [CC, *FLAGS, "-c", source, "-o", str(output)]
            print("  $ " + " ".join(command))
            subprocess.run(command, cwd=ROOT, check=True)
            objects.append(str(output))
        executable = temp / "imgview.elf"
        command = [LD, "-m", "elf_i386", "-static", "--no-undefined",
                   "--build-id=none", "-T", "browser.ld", *objects, "-o", str(executable)]
        print("  $ " + " ".join(command))
        subprocess.run(command, cwd=ROOT, check=True)
        host_build.validate_browser_elf(executable)
    print("IMGVIEW ELF LINK TEST PASSED: kernel API references resolved")
    return 0


if __name__ == "__main__":
    try:
        raise SystemExit(main())
    except (OSError, subprocess.CalledProcessError, RuntimeError) as exc:
        print(f"test_imgview_link: FAILED: {exc}", file=__import__("sys").stderr)
        raise SystemExit(1)
