# IPSOS HTTPS / TLS client

## Current implementation

IPSOS includes a single-session TLS 1.2/1.3 client based on Mbed TLS 4.1.2. The Mbed TLS
static archives are linked into `browser` and `get`; the TLS library is not linked
into the BIOS kernel. The transport adapter is in `src/apps/net/tls_client.c` and the
URL/HTTP adapter is in `src/apps/net/http_client.c`.

The client requires TLS certificate verification (`MBEDTLS_SSL_VERIFY_REQUIRED`),
loads trust anchors from `/etc/ssl/certs/ca-certificates.crt`, sets the requested
hostname for SNI/hostname verification, and rejects an invalid or expired chain. No
insecure verification mode is provided. A missing trust store, unsuitable system
clock, or unavailable entropy source causes the connection to fail.

TLS 1.2 and TLS 1.3 client modes are enabled in the Mbed TLS configuration. Legacy
SSL protocols are intentionally not implemented. CRL and OCSP revocation checking are
not implemented. The current TCP stack is a single-connection, IPv4-only educational
implementation and is not yet a hardened general-purpose transport.

## Platform requirements

- The IPSOS CMOS RTC must be set correctly and represent UTC. The client refuses to
  perform certificate-date checks when the clock is earlier than 2020-01-01.
- The CPU must expose RDRAND. The entropy callback uses RDRAND and fails closed if it
  is unavailable; there is no weak PRNG fallback.
- QEMU targets default to `-cpu max` so the virtual CPU exposes the RDRAND feature.
- The trust bundle must exist at
  `/etc/ssl/certs/ca-certificates.crt`. `make setup` installs the bundled
  `external/certs/cacert.pem` only when no trust bundle exists already.

## Build and install

On the host:

```sh
make tls-lib
make browser get
make sync-to-image
```

Inside IPSOS, after the source tree and static archives have been synchronized:

```text
make setup
get https://example.com/ /home/example.html
browser
```

`make setup` builds and installs Browser, GET and the PNG/JPEG viewer, creates the
system directories, installs a default CA bundle if needed, and writes
`/etc/ipsos/packages.conf`.

## Known limitations and verification status

- One global TCP session; no parallel HTTPS requests.
- IPv4 only; no IPv6 literals or IPv6 transport.
- GET does not follow redirects. Browser follows at most four page redirects.
- HTTP response buffers are bounded (24 KiB in GET, 32 KiB in Browser).
- No cookies, compression, keep-alive, OCSP or CRL checks.
- This integration has passed host regression tests, freestanding Mbed TLS builds,
  strict C compilation and static ELF linking (including the embedded TCC linker).
  A live HTTPS handshake and real request still need to be tested in QEMU.

Do not treat successful compilation or ELF linking as proof that a live HTTPS
connection works. The next acceptance test is to boot QEMU with the RTL8139 network,
confirm DHCP and RDRAND availability, set the RTC correctly, run `make setup`, and
fetch a known HTTPS endpoint with `get`.
