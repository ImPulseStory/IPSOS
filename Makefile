# IPSOS host build. The same Buildfile is consumed by the in-guest TCC make.
CROSS ?= i686-elf-
CC = $(CROSS)gcc
LD = $(CROSS)ld
OBJCOPY = $(CROSS)objcopy
NASM ?= nasm
PYTHON ?= python3
HOST_CC ?= cc
SYNC_FORCE ?= 0
SYNC_AFTER_RUN ?= 1

QEMU ?= qemu-system-i386
QEMU_MEMORY ?= 256M
QEMU_CPU ?= max
QEMU_GPU ?= virtio-gpu-pci,xres=1280,yres=800,edid=on
QEMU_DISPLAY ?= gtk,full-screen=on,zoom-to-fit=on
QEMU_VIRGL_GPU ?= virtio-gpu-gl,xres=1280,yres=800,edid=on
QEMU_VIRGL_DISPLAY ?= gtk,gl=on,full-screen=on,zoom-to-fit=on
IMAGE ?= ipsos.img

.PHONY: all build browser get imgview apps tls-lib fetch-deps disk-init disk-update sync-to-image sync-from-image sync-check repair-dirs install host-install clean format-disk check-image run run-virgl rungdb rungdb-virgl test-selfhost test-browser test-tcc-tls-link test-tls-dispatch test-sync-dirs test-sync-transaction test-sync-incremental test-fat32 test-get sync-inspect

# `all` builds the host reference kernel, syncs sources first, then stages the
# image. This order prevents a rejected source-sync from changing the boot slot.
all: build disk-init
ifeq ($(SYNC_FORCE),1)
	$(PYTHON) tools/fat32_sync.py to --image $(IMAGE) --project . --force
	$(PYTHON) tools/host_build.py stage-image --image $(IMAGE) --force-kernel
else
	$(PYTHON) tools/fat32_sync.py to --image $(IMAGE) --project .
	$(PYTHON) tools/host_build.py stage-image --image $(IMAGE)
endif

build:
	$(PYTHON) tools/host_build.py build --cc $(CC) --ld $(LD) --objcopy $(OBJCOPY) --nasm $(NASM)

# Build the user-space browser ELF separately; kernel.elf supplies API symbol addresses.
tls-lib:
	$(PYTHON) tools/build_mbedtls_i386.py

browser: build tls-lib
	$(PYTHON) tools/host_build.py browser --cc $(CC)

get: build tls-lib
	$(PYTHON) tools/host_build.py get --cc $(CC)

# Build the standalone PNG/JPEG viewer; stb_image remains out of kernel. 
imgview: build
	$(PYTHON) tools/host_build.py imgview --cc $(CC)

# Build every currently available optional userland app; no kernel flashing.
apps: build browser get imgview

# Download pinned optional third-party sources; this does not build or install them.
fetch-deps:
	bash ./tools/fetch_optional_deps.sh

disk-init:
	$(PYTHON) -c 'from pathlib import Path; p=Path("$(IMAGE)"); p.parent.mkdir(parents=True,exist_ok=True); f=p.open("a+b"); f.truncate(max(f.seek(0,2),64*1024*1024)); f.close()'

disk-update: build disk-init
	$(PYTHON) tools/host_build.py stage-image --image $(IMAGE)

sync-to-image: disk-init
ifeq ($(SYNC_FORCE),1)
	$(PYTHON) tools/fat32_sync.py to --image $(IMAGE) --project . --force
else
	$(PYTHON) tools/fat32_sync.py to --image $(IMAGE) --project .
endif

# Run only after QEMU has exited. This imports guest edits back into the host
# checkout and backs up replaced host files under .host-sync-backup/.
sync-from-image:
	$(PYTHON) tools/fat32_sync.py from --image $(IMAGE) --project .

sync-check:
	$(PYTHON) tools/fat32_sync.py check --image $(IMAGE) --project .

# On the host, install means prepare ipsos.img. Inside the guest, `make install`
# writes the just-built kernel to the active BIOS boot slot.
install: all

# Explicitly replace guest sources and active kernel with the host checkout/build.
host-install: build disk-init
	$(PYTHON) tools/fat32_sync.py to --image $(IMAGE) --project . --force
	$(PYTHON) tools/host_build.py stage-image --image $(IMAGE) --force-kernel

clean:
	rm -rf build bin

format-disk:
	rm -f $(IMAGE)
	$(PYTHON) -c 'from pathlib import Path; p=Path("$(IMAGE)"); p.write_bytes(bytes(64*1024*1024))'

# Running an already prepared image must not rebuild the host kernel or sync
# the complete source tree before every QEMU launch.
check-image:
	@test -s "$(IMAGE)" || { echo "Disk image '$(IMAGE)' is missing or empty. Run 'make all' once to build and prepare it."; exit 1; }

# `make run` only boots the current image. Guest source edits are imported
# after QEMU exits unless SYNC_AFTER_RUN=0 is explicitly requested.
run: check-image
	@$(QEMU) -cpu $(QEMU_CPU) -m $(QEMU_MEMORY) -vga none -device $(QEMU_GPU) -display $(QEMU_DISPLAY) -drive file=$(IMAGE),format=raw,if=ide,index=0 -netdev user,id=ipsosnet -device rtl8139,netdev=ipsosnet -debugcon stdio -no-shutdown; qrc=$$?; \
	if [ "$(SYNC_AFTER_RUN)" = "1" ]; then $(PYTHON) tools/fat32_sync.py from --image $(IMAGE) --project .; src=$$?; else src=0; fi; \
	test $$qrc -eq 0 || exit $$qrc; exit $$src

run-virgl: check-image
	@$(QEMU) -cpu $(QEMU_CPU) -m $(QEMU_MEMORY) -vga none -device $(QEMU_VIRGL_GPU) -display $(QEMU_VIRGL_DISPLAY) -drive file=$(IMAGE),format=raw,if=ide,index=0 -netdev user,id=ipsosnet -device rtl8139,netdev=ipsosnet -debugcon stdio -no-shutdown; qrc=$$?; \
	if [ "$(SYNC_AFTER_RUN)" = "1" ]; then $(PYTHON) tools/fat32_sync.py from --image $(IMAGE) --project .; src=$$?; else src=0; fi; \
	test $$qrc -eq 0 || exit $$qrc; exit $$src

rungdb: check-image
	@$(QEMU) -cpu $(QEMU_CPU) -m $(QEMU_MEMORY) -vga none -device $(QEMU_GPU) -display $(QEMU_DISPLAY) -drive file=$(IMAGE),format=raw,if=ide,index=0 -netdev user,id=ipsosnet -device rtl8139,netdev=ipsosnet -debugcon stdio -no-shutdown -s -S; qrc=$$?; \
	if [ "$(SYNC_AFTER_RUN)" = "1" ]; then $(PYTHON) tools/fat32_sync.py from --image $(IMAGE) --project .; src=$$?; else src=0; fi; \
	test $$qrc -eq 0 || exit $$qrc; exit $$src

rungdb-virgl: check-image
	@$(QEMU) -cpu $(QEMU_CPU) -m $(QEMU_MEMORY) -vga none -device $(QEMU_VIRGL_GPU) -display $(QEMU_VIRGL_DISPLAY) -drive file=$(IMAGE),format=raw,if=ide,index=0 -netdev user,id=ipsosnet -device rtl8139,netdev=ipsosnet -debugcon stdio -no-shutdown -s -S; qrc=$$?; \
	if [ "$(SYNC_AFTER_RUN)" = "1" ]; then $(PYTHON) tools/fat32_sync.py from --image $(IMAGE) --project .; src=$$?; else src=0; fi; \
	test $$qrc -eq 0 || exit $$qrc; exit $$src

# Rebuild a native host TCC from the vendored sources, compile every Buildfile
# entry with it, then use its internal ELF linker. This is an offline self-host
# regression test; it does not touch ipsos.img.
test-selfhost:
	$(PYTHON) tools/test_selfhost.py

# Host-side regression tests for the standalone HTML/CSS and JS bootstrap engines.
test-browser: tls-lib
	mkdir -p build/tests
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -I src/apps/browser tools/test_browser_engine.c src/apps/browser/browser_engine.c -o build/tests/browser-engine
	build/tests/browser-engine
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -I src/apps/browser tools/test_browser_js.c src/apps/browser/browser_js.c src/apps/browser/browser_engine.c -o build/tests/browser-js
	build/tests/browser-js
	$(HOST_CC) -m32 -std=gnu99 -ffreestanding -fno-stack-protector -fno-pic -fno-pie -nostdinc -I./src -I./src/include -I./src/tcc/tinycc/include -I./src/tcc/tinycc -Wall -Wextra -Werror -fsyntax-only src/apps/browser/browser_app.c src/apps/browser/browser_engine.c src/apps/browser/browser_js.c
	$(PYTHON) tools/test_browser_link.py
	$(PYTHON) tools/test_browser_input.py

# Compatibility target: a normal FAT32 sync already creates missing system directories.
repair-dirs:
	$(PYTHON) tools/fat32_sync.py to --image $(IMAGE) --project .


# FAT32 round-trip, LFN, migration, backup and sync regression suite.
test-sync-incremental test-sync-dirs test-sync-transaction test-fat32:
	$(PYTHON) tools/test_fat32_sync.py

# Show the FAT32 guest root directory tree and verify /src/IPSOS placement.
sync-inspect:
	$(PYTHON) tools/fat32_sync.py inspect --image $(IMAGE)

.PHONY: test-get
test-get: tls-lib
	mkdir -p build/tests
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror -I src/apps/get tools/test_http_response.c src/apps/get/http_response.c -o build/tests/get-http-response
	build/tests/get-http-response
	$(PYTHON) tools/test_get_link.py

.PHONY: test-imgview
test-imgview:
	mkdir -p build/tests
	$(HOST_CC) -std=c11 -O2 -Wall -Wextra -Werror tools/test_imgview_decode.c src/apps/imgview/stb_image_impl.c -o build/tests/imgview-decode
	$(PYTHON) tools/test_imgview_decode.py
	$(PYTHON) tools/test_imgview_link.py


# Link the HTTPS-enabled Browser/GET apps with the project's own TinyCC.
# This exercises the same i386 static Mbed TLS archives used by guest `make`.
test-tcc-tls-link: tls-lib
	$(PYTHON) tools/test_tcc_tls_link.py


# Verify HTTPS connection errors reach Browser/GET as useful TLS diagnostics.
test-tls-dispatch:
	mkdir -p build/tests
	$(HOST_CC) -std=c11 -Wall -Wextra -Werror tools/test_https_dispatch.c src/apps/net/http_client.c -o build/tests/https-dispatch
	build/tests/https-dispatch
