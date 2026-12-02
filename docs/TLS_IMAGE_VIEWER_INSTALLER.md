# IPSOS HTTPS, image viewer and userland packages

Status at this revision:

- **Image viewer:** implemented as `/usr/bin/imgview` source/build target for PNG
  and JPEG, with fit/100%/zoom controls and file/dimension/pixel limits. Host
  decoder and standalone ELF link tests pass; both imgview C sources also compile
  with the project's TCC, but in-guest `make imgview` and QEMU GUI runtime still
  need verification.
- **TCP stream:** a first blocking, single-connection stream API now exists and
  `net_http_get()` uses it. It supports DNS, MSS-based chunking, ACK waits,
  retransmission attempts, a bounded receive ring and EOF/timeout reporting.
  It is a minimal foundation, not a fully hardened RFC TCP implementation.
- **HTTPS/TLS:** Mbed TLS 4.1.2 is built as i386 static archives and linked into
  the Browser and GET ELF files, never into the kernel. A TCP BIO adapter,
  RDRAND-backed PSA entropy callback, RTC-backed certificate time checks,
  SNI, mandatory CA-chain validation and hostname verification are wired up.
  The client profile supports TLS 1.2 and TLS 1.3; legacy SSL and TLS 1.0/1.1
  are disabled. A successful end-to-end handshake in QEMU is still pending.
- **Userland setup:** `make setup`, `make apps`, `make browser`, `make get`,
  and `make imgview` build the available apps. `make setup` installs the default
  CA bundle only when no user-managed trust store exists.

The tests run so far include host tests, Browser/GET static links with the project's
TinyCC, and an independent self-host kernel compile/link. All 50 kernel build entries
compile and link with TCC, but the flat image remains over the BIOS slot limit
(606,732 bytes versus 585,728 bytes). None of these tests prove a successful TLS
handshake or GUI runtime in QEMU.

## Design rule: keep optional code out of the kernel

The kernel should provide only the stable primitives that applications need:

- a bounded TCP byte-stream API;
- DNS and network-device access;
- file access through the existing FAT32/stdio interfaces;
- framebuffer/window drawing APIs;
- a CPU hardware-random primitive (the TLS app adapts it to the PSA entropy API);
- a monotonic clock and a wall-clock API.

TLS, HTTP policy, image decoding, browser rendering and other optional features
must be linked into separate ELF applications. IPSOS does not currently have
process isolation or a dynamic loader, so this means static-linking the library
into the app ELF (not into `kernel.elf`). It reduces kernel size, but does not
provide a memory-protection boundary: applications currently execute in the
same privileged address space. A later MMU/user-mode milestone is required
before third-party parsers can be considered strongly sandboxed.

## HTTPS/TLS integration and remaining limits

Mbed TLS **4.1.2** is pinned in `tools/fetch_optional_deps.sh`, built as
freestanding i386 static archives by `make tls-lib`, and linked into Browser and
GET. The TLS adapter is `src/apps/net/tls_client.c`; the shared HTTP(S) layer is
`src/apps/net/http_client.c`. The configured client supports TLS 1.2 and TLS 1.3,
uses SNI, requires CA-chain and hostname validation, checks certificate validity
against the CMOS-backed clock, and fails closed if RDRAND, valid time, or the CA
trust store is unavailable. SSLv2/v3 and TLS 1.0/1.1 are intentionally disabled.

The full Mbed TLS source tree is a host-side build input. The guest receives only
the staged public headers, IPSOS-specific configuration, CA bundle, and the three
i386 static libraries. `tools/fat32_sync.py` explicitly retains those three
`external/lib/i386/*.a` files while excluding the full upstream source checkout.

Important limitations remain:

1. The TCP transport is a minimal, blocking, single-connection implementation. It
   has no congestion control, out-of-order receive queue, SACK, window scaling, or
   IPv6. TCP sequence validation, FIN/RST handling, retransmission and window
   management need packet-level regression testing.
2. Entropy is currently sourced from CPU RDRAND. If the CPU or virtual CPU does not
   expose RDRAND, TLS initialization fails closed. A virtio-rng driver would be a
   useful additional source, rather than a silent weak fallback.
3. The clock comes from the CMOS RTC and is interpreted as UTC. An unset or
   implausibly old clock causes certificate validation to fail. The current
   32-bit `time_t` also needs a 2038-safe upgrade in a future system milestone.
4. The bundled CA store is a snapshot. Updating it and adding CRL/OCSP revocation
   checks are future work. There is deliberately no insecure certificate bypass.
5. The client currently implements HTTPS GET only. `get` does not follow redirects
   and is limited by its bounded response buffer. Browser follows a small number
   of redirects, but HTTP compression, cookies and persistent connections are not
   implemented.
6. Apps are separate ELF files but still execute in the shared privileged address
   space. Static-linking Mbed TLS into Browser/GET keeps it out of the kernel; it
   does not provide process isolation or a security sandbox.

Host regression tests and an independent TinyCC static-link test pass for both
Browser and GET. The TinyCC test verifies 32-bit ELF output and the 1 MiB app-loader
limit. A successful live HTTPS handshake, certificate rejection cases, fragmented
TLS records, and full `make setup` execution inside QEMU still need verification.

## PNG/JPEG viewer

Candidate prototype decoder: **stb_image 2.34**, which supports PNG and baseline
and progressive JPEG and can decode from a memory buffer or custom I/O. It is a
small single-header C library, so it can be statically linked into `imgview`
without adding it to the kernel. Upstream explicitly warns that security fixes
may take time and advises against stb if that risk is unacceptable. Therefore:

- cap file bytes, width, height and total decoded pixels before allocating the
  final framebuffer image;
- use checked multiplication for `width * height * 4`;
- reject zero dimensions, integer overflow and unsupported formats;
- decode into an app-owned buffer and free it on every exit path;
- do not compile SIMD paths for the initial i386 build;
- keep malformed/truncated-image tests in the host suite;
- treat process isolation as a prerequisite for claiming robust protection
  against malicious images.

A stronger decoder such as Wuffs should be re-evaluated when its JPEG decoder
is available in a stable release suitable for this build. Do not silently use
an experimental parser as a security boundary.

The implemented app opens `imgview /path/to/image.png` or JPG from FAT32, shows a
clipped image inside a resizable IPSOS window, preserves aspect ratio, and provides
fit/100%/zoom controls. Alpha is composited over a neutral background. The file
manager launches `imgview` for `.png`, `.jpg`, and `.jpeg` names. Host tests cover
transparent PNG, JPEG, truncated input, and standalone ELF linking; the project's
TCC compiles both viewer source files. In-guest build and QEMU runtime, including
resize/clipping interaction, remain to be tested.

## Userland install flow

The kernel-flashing command `make install` is intentionally unchanged. It
continues to replace the active BIOS kernel slot with rollback verification.

The separate guest command `make setup` is the userland bootstrap. It creates
standard system directories, compiles currently available apps and writes
`/etc/ipsos/packages.conf`. `make apps` only compiles the current app registry.
`make list` shows available and planned packages. At this stage the available
apps are `browser`, `get`, and `imgview`; the TLS client libraries are statically
linked into `browser` and `get`, and `make setup` installs the default CA bundle.

Host-side `make apps` compiles the same currently available optional apps using
the configured i386 cross compiler. It does not flash the kernel or modify a
user disk image.

The current `make setup` creates the directory skeleton, installs the bundled CA
trust store if one is not already present, and writes the package manifest after
building `browser`, `get`, and `imgview`.

The intended final package layout is:

- `/usr/bin/` — standalone app ELF files (`browser`, `get`, `imgview`);
- `/usr/lib/ipsos/` — optional static libraries and shared support archives
  used during app linking; no TLS/image decoder objects in the kernel;
- `/usr/share/ipsos/` — app metadata and documentation;
- `/etc/ssl/certs/` — CA bundle used by the HTTPS client;
- `/etc/ipsos/packages.conf` — installed package manifest;
- `/var/cache/ipsos/` — downloaded package/source cache;
- `/var/log/ipsos/` — setup/build logs when logging is added.

## Verification gates

The implementation is not considered runtime-verified until tests cover:

- local TLS 1.2 and 1.3 servers;
- trusted chain + matching hostname succeeds;
- unknown CA, expired cert, wrong hostname and invalid clock fail;
- interrupted TCP streams, fragmented TLS records and larger responses;
- `get https://...` writes the exact binary response, not a NUL-terminated
  text copy;
- the browser uses the same TLS transport as `get`.

The image viewer is not complete until tests cover valid PNG (including alpha),
valid JPEG (baseline and progressive), truncated inputs, malformed chunks,
maximum dimensions, allocation failure, clipping and window resize.
