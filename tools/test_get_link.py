#!/usr/bin/env python3
"""Compile/link the standalone GET utility against exported kernel symbols."""
from __future__ import annotations
import subprocess
import tempfile
from pathlib import Path
import host_build

ROOT = Path(__file__).resolve().parent.parent
CC = "cc"
FLAGS = ["-m32", "-Os", "-std=gnu99", "-ffreestanding", "-nostdlib",
         "-nostartfiles", "-nodefaultlibs", "-fno-stack-protector", "-fno-pic",
         "-fno-pie", "-fno-builtin", "-fno-asynchronous-unwind-tables",
         "-fno-unwind-tables", "-nostdinc", "-DIPSOS_SELFHOST", "-I./src",
         "-I./src/include", "-I./src/tcc/tinycc/include", "-I./src/tcc/tinycc",
         "-I./external/config", "-I./external/include",
         "-I./external/include/builtin", "-Wall", "-Wextra", "-Werror"]
SOURCES = ["src/apps/get/get_app.c", "src/apps/get/http_response.c",
           "src/apps/net/tls_client.c", "src/apps/net/http_client.c",
           "tools/browser_link_test_stubs.c"]

def main() -> int:
    with tempfile.TemporaryDirectory(prefix="ipsos-get-link-") as temp_name:
        temp = Path(temp_name)
        objects = []
        for i, source in enumerate(SOURCES):
            output = temp / f"{i:02d}.o"
            subprocess.run([CC, *FLAGS, "-c", source, "-o", str(output)], cwd=ROOT, check=True)
            objects.append(str(output))
        executable = temp / "get.elf"
        subprocess.run(["ld", "-m", "elf_i386", "-static", "--no-undefined",
                        "--build-id=none", "-T", "get.ld", *objects, "-L", "external/lib/i386",
                        "--start-group", "-lmbedtls", "-lmbedx509", "-lmbedcrypto",
                        "--end-group", "-o", str(executable)],
                       cwd=ROOT, check=True)
        host_build.validate_browser_elf(executable)
    print("GET ELF LINK TEST PASSED: all kernel API references resolved")
    return 0

if __name__ == "__main__":
    raise SystemExit(main())
