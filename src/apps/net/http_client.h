#ifndef IPSOS_HTTP_CLIENT_H
#define IPSOS_HTTP_CLIENT_H
#include <stdint.h>
int ips_http_get(const char *url, char *response, uint32_t capacity,
                 uint32_t *response_size);
#endif
