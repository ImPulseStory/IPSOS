# IPSOS root CA bundle

`cacert.pem` is a PEM trust bundle copied from the build environment's system CA store on 2026-10-07 (153 certificates, 229077 bytes). The installer copies it to `/etc/ssl/certs/ca-certificates.crt` only when no trust store already exists, so a user-managed newer bundle is preserved.

Certificate validation is mandatory. If this file is missing, invalid, or the RTC clock is not set correctly, HTTPS fails closed. Update the trust store as new roots are added or retired.
