#ifndef IPSOS_TLS_CLIENT_H
#define IPSOS_TLS_CLIENT_H
#include <stdint.h>

/* Single-session TLS 1.2/1.3 client. Server certificates and hostnames are
   always verified; there is intentionally no insecure mode.
   Returns -4 for DNS failure, -6 for TCP timeout, and -10 for TLS/setup errors. */
int ips_tls_connect(const char *hostname, uint16_t port);
int ips_tls_write(const void *data, uint32_t length);
int ips_tls_read(void *data, uint32_t capacity, uint32_t timeout_ms);
void ips_tls_close(void);
const char *ips_tls_last_error(void);

#endif
