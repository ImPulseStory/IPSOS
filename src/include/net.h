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
/* Fetches one plain-HTTP URL. HTTPS is deliberately rejected until TLS exists. */
int net_http_get(const char *url, char *response, uint32_t capacity, uint32_t *response_size);

#endif
