#ifndef IPSOS_NET_H
#define IPSOS_NET_H

#include <stdint.h>

int net_init(void);
int net_start_service(void);
void net_service(void *arg);
int net_is_ready(void);
int net_is_service_running(void);
void net_get_ipv4(uint8_t out[4]);
void net_get_mac(uint8_t out[6]);
int net_ping(const char *ipv4, uint32_t timeout_ms, uint32_t *rtt_ms);
/* Minimal blocking single-session TCP stream. Host names are resolved via DNS.
   write returns the full length or a negative error; no concurrent sockets. */
int net_tcp_connect(const char *host, uint16_t port);
int net_tcp_write(const void *data, uint32_t length);
/* read returns bytes, 0 on peer EOF, -2 on timeout, or -1 on connection error.
   A timeout of zero waits indefinitely. This is not yet a full RFC TCP stack. */
int net_tcp_read(void *data, uint32_t capacity, uint32_t timeout_ms);
void net_tcp_close(void);
/* Fetches one plain-HTTP URL. HTTPS remains rejected until verified TLS exists. */
int net_http_get(const char *url, char *response, uint32_t capacity, uint32_t *response_size);

#endif
