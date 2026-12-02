# Optional third-party dependencies

The full Mbed TLS 4.1.2 / TF-PSA-Crypto source checkout is a host-side build
input. Run `make fetch-deps` to fetch pinned source inputs, then `make tls-lib`
to build i386 archives and stage the public headers.

Only `external/include/`, `external/lib/i386/`, `external/config/`, and
`external/certs/` are needed in the guest. `tools/fat32_sync.py` deliberately
excludes `external/src/mbedtls/` from the 64 MiB FAT32 image: the guest links the
prebuilt archives and compiles TLS-aware applications using staged headers.
The full source checkout remains on the host for reproducible rebuilds.

Neither Mbed TLS nor stb_image is part of the kernel build. Mbed TLS is linked
into network-aware app ELFs; stb_image is linked into `imgview`.
