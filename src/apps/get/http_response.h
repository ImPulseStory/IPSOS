#ifndef IPSOS_GET_HTTP_RESPONSE_H
#define IPSOS_GET_HTTP_RESPONSE_H
#include <stdint.h>
int get_http_parse_response(uint8_t *response, uint32_t response_size,
                            uint32_t *body_offset, uint32_t *body_size);
#endif
