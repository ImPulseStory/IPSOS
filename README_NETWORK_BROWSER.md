# IPSOS networking and browser status

This document describes the networking/browser implementation in this source tree.
It is an educational bring-up stack, not a general-purpose Internet stack or a modern
web browser.

## QEMU setup

The QEMU run targets attach an RTL8139 adapter to user-mode networking:

```sh
-netdev user,id=ipsosnet -device rtl8139,netdev=ipsosnet
```

The driver only supports the RTL8139 PCI device. The guest starts DHCP and has a
QEMU-specific fallback configuration for the default user network if no lease is
received during the retry window.

## Diagnostics and use

Run `net` in the terminal. It reports whether the RTL8139 device initialized, whether
the network service task started, DHCP/configuration state, and TX/RX counters.

Useful test sequence:

```text
net
ping 10.0.2.2
make get
get https://example.com/ /home/example.html
browser
```

The standalone `get` utility is built independently of the BIOS kernel with
`make get` (host: `make get`, guest: `make get`). It downloads binary-safe HTTP/1.x
response bodies to FAT32, recognizes `Content-Length` and decodes
`Transfer-Encoding: chunked`. Usage is `get http[s]://URL destination`. Both plain HTTP
and HTTPS are routed through `ips_http_get()`; HTTPS uses the app-linked Mbed TLS client
and mandatory certificate verification. The existing `fopen()` / `fwrite()` /
`fclose()` stdio layer writes the downloaded body to FAT32. The implementation is
intentionally bounded by a 24 KiB response buffer and one global TCP connection. `get`
does not yet follow redirects and is not an arbitrary-size downloader.

The browser accepts `http://...` and `https://...` URLs, and prefixes `http://` when a
bare host is typed. Page loads, CSS and external script resources use the shared HTTP
client, so HTTPS resources go through TLS too. Browser page navigation follows up to
four HTTP redirects. Network requests run in a separate task, so DNS/TCP waits do not
block the window/input loop. Only one browser request is allowed at a time because the
network stack has one global TCP client.

The Browser ELF is launched by `exec_elf()`, which waits for its task group and thereby
suspends the terminal task that normally drains the PS/2 keyboard queue. For this
reason the Browser event loop polls the already-registered non-blocking `readKey()` API
itself and passes keys to the address-bar/page handler. Its `char` result is converted
through `unsigned char` so extended navigation-key codes are preserved. Mouse events
continue to arrive through the desktop window-manager callback.

The browser reports distinct errors for missing RTL8139, missing network task, DHCP,
DNS, ARP, TCP connect timeout, oversized request, empty response and TX failure.

## RTL8139 driver

`src/drivers/rtl8139.c`:

- Finds PCI vendor/device `10EC:8139`, requires an I/O BAR, enables PCI I/O and bus
  mastering, resets the adapter, reads the MAC, and programs the 8 KiB RX ring and four
  TX buffers.
- Uses polling rather than NIC interrupts.
- Checks TX completion (`OWN` plus `TOK`) instead of assuming that DMA completion alone
  means the frame was transmitted.
- Drops undersized-output frames as whole frames instead of silently returning a
  truncated Ethernet frame; plausible bad receive frames are consumed from the ring.
- Tracks TX/RX successes, errors, TX timeouts and RX drops for the `net` command.

The receive buffer uses the RTL8139 WRAP setting and reserves extra storage after the
8 KiB ring for a frame that crosses the end of the ring. This code has been audited
against the RTL8139 register documentation, but it has not been exercised against a
live QEMU device in this environment.

## Network stack

`src/net/net.c` implements Ethernet, ARP, IPv4, ICMP echo, DHCPv4, DNS A lookup, one
minimal TCP client, and a plain HTTP/1.0 GET. The TCP client now exposes a blocking
single-session stream interface with MSS-sized writes, bounded ring-buffer reads,
basic ACK/retransmission handling, EOF and timeout reporting. The HTTP helper uses
that stream API internally.

Remaining limitations include:

- IPv4 only; no IPv6, IP fragmentation/reassembly, or general socket API.
- One active TCP connection; in-order receive only; no out-of-order queue, SACK,
  window scaling or congestion control. Retries and FIN/RST handling remain minimal
  and need packet-level regression tests.
- Mbed TLS 4.1.2 is statically linked into Browser and GET. TLS 1.2 and TLS 1.3
  client protocol versions are enabled; SSLv2/v3 and TLS 1.0/1.1 are disabled.
  Certificate-chain, validity-time and hostname checks are mandatory; there is no
  insecure bypass. CRL/OCSP revocation checking is not implemented.
- HTTPS requires a valid CMOS RTC clock (interpreted as UTC), at least 2020-01-01,
  `/etc/ssl/certs/ca-certificates.crt`, and CPU RDRAND support. If entropy, time or the
  trust store is unavailable, the client fails closed. QEMU targets now use `-cpu max`
  by default so the virtual CPU exposes RDRAND.
- `get` and `browser` still cap each complete HTTP response at 24/32 KiB respectively.
  `get` does not follow redirects; Browser follows at most four.
- No cookies, content compression or persistent connections.

HTTP traffic is not encrypted. HTTPS requests have TLS encryption and server
certificate/hostname validation in the client code, but this integration has only
passed compile/link and host regression tests so far; a live HTTPS handshake must still
be tested in QEMU before relying on it for sensitive information.

## Browser application and HTML/CSS/JS status

The GUI browser is now a standalone ELF application, not part of the BIOS kernel.
The guest command `make browser` compiles:

- `src/apps/browser/browser_app.c` — window, address bar, history, links and HTTP loading;
- `src/apps/browser/browser_engine.c/.h` — bounded HTML/CSS text-grid renderer;
- `src/apps/browser/browser_js.c/.h` — a deliberately small inline/external-script bootstrap interpreter.

The executable is written to `/usr/bin/browser`; `browser` and `web` launch it through
`exec_elf()`. The host build has a matching `make browser` target that emits
`bin/browser.elf`. It first builds `kernel.elf` because the standalone browser links
against its exported API symbol addresses; browser source files themselves are not in
the kernel `Buildfile` and do not consume BIOS kernel space. Inside IPSOS, `make browser`
uses the embedded TCC and writes `/usr/bin/browser` without rebuilding the kernel.

The HTML/CSS renderer supports structural elements, headings, paragraphs, ordered and
unordered lists, tables, links, blockquotes, preformatted text, image alt text, basic
form placeholders, inline/style-tag/external CSS, tag/class/id/attribute/compound and
simple descendant/child selectors, specificity, common pseudo-classes, colors,
backgrounds, left/center/right/justified text alignment (justified lines stretch
inter-word spaces in the text grid), text transforms (`uppercase`, `lowercase`, `capitalize`),
text decoration (`underline`, `line-through`), display visibility, white-space,
coarse margins, `text-indent` in 8-pixel text cells, and list markers (`disc`, `circle`,
`square`, `decimal`, `lower-alpha`, `upper-alpha`, `none`). It also recognizes semantic
`dl`/`dt`/`dd`, `figure`/`figcaption`, `details`/`summary`, `address`, `u` and `ins`, and
closes standard HTML void elements even when they are not written with `/>`. `<mark>`
receives a default highlight unless CSS overrides it.
It remains a text-grid renderer: there is no CSS box model, flexbox, grid, positioning,
pixel-accurate font layout, image decoding or full HTML5 DOM.

The JavaScript bootstrap currently supports bounded `var`/`let`/`const` string variables
shared across inline and fetched external script blocks, `+` concatenation,
`document.write`, `document.title`, and limited DOM operations:
`getElementById`, `querySelector("#id")`, `innerHTML`, `textContent`, `innerText`,
`className`, `classList.add/remove/toggle`, selected `style` property assignments, and
`setAttribute` for a small allow-list of attributes (including `hidden`). `querySelector`
currently accepts ID selectors only. Up to four external `script src`
resources are fetched over HTTP or HTTPS, with at most 4 KiB of source per script;
scripts are evaluated in document order. Text and
attribute values are escaped before being written back into the HTML source. CSS is then
parsed again over the mutated markup, so script-driven class/style changes can affect
rendering. Unsupported statements are skipped. This is not ECMAScript-compliant and
does not run modules, timers, event handlers, `fetch`, promises, frameworks or browser
APIs; it is not a safe execution sandbox.

The shared HTTP client supports HTTP and HTTPS via the TLS 1.2/1.3 client described above.
Cookies, content compression and persistent connections are not supported. The HTML
renderer remains text-grid based and does not embed decoded PNG/JPEG images in pages;
use the separate `imgview` application for local image files.

## Full-browser feasibility

Loading a modern application such as `chatgpt.com` requires at least a maintained
HTML/DOM implementation, CSS layout and painting, a JavaScript engine with browser
APIs, asynchronous resource loading, secure TLS with certificate validation, cookies
and storage, and a robust HTTP/TCP implementation. IPSOS now has an initial TLS 1.2/1.3
client, but its TCP and browser implementations remain far from those requirements.
A JS interpreter by itself is not a browser engine.

IPSOS currently runs applications in a shared Ring 0 address space with no process
memory isolation. Running untrusted page scripts there would allow a page bug to corrupt
kernel memory. Before embedding a substantial web engine, IPSOS needs memory protection
and isolated user processes, plus a much more complete TCP/browser runtime. The current
TLS 1.2/1.3 client is a first secure-transport milestone, not a production-ready browser
security boundary. This remains an architectural project, not a patch-sized feature.

## Build and verification notes

`make browser` is separate from the kernel build. The ELF loader accepts a browser file
up to 1 MiB, while its loaded PT_LOAD segments must remain in the dedicated
`0x00C00000..0x00F00000` execution window. This is a size limit, not process isolation:
applications still share the kernel address space.

Run `make tls-lib` to build the freestanding i386 Mbed TLS static archives, then
`make browser` / `make get` to link them into the standalone applications. On the host,
`make sync-to-image` copies the source tree and archives into the FAT32 image; inside
IPSOS, `make setup` installs the apps and default CA bundle under `/etc/ssl/certs/`.
The guest sync omits the entire Mbed TLS source checkout (host-side build input) and
ships only staged public headers, the i386 static archives, the configuration and CA
bundle needed to compile/link the TLS-aware apps. This keeps the 64 MiB image practical.

Run `make test-imgview test-browser test-get test-tcc-tls-link` for the image viewer, HTML/CSS,
inline/external-JS, 32-bit syntax and standalone ELF link/load-window regressions.
`test-tcc-tls-link` also checks Browser and GET with the project's own TinyCC and the
actual guest Mbed TLS static archives. The host regression programs are
`tools/test_browser_engine.c`, `tools/test_browser_js.c` and
`tools/test_browser_link.py`. `tools/test_fat32_sync.py` exercises the active FAT32 path.
A QEMU runtime test must still be performed in the user's environment; this build
container does not include `qemu-system-i386` or the `i686-elf` cross-toolchain.

