#include "http_response.h"

static int parse_decimal(const uint8_t *text, uint32_t length, uint32_t *value)
{
    uint32_t result = 0;
    uint32_t i = 0;
    if (!text || !value) return -1;
    while (i < length && text[i] >= '0' && text[i] <= '9') {
        uint32_t digit = (uint32_t)(text[i] - '0');
        if (result > (0xFFFFFFFFu - digit) / 10u) return -1;
        result = result * 10u + digit;
        ++i;
    }
    if (!i) return -1;
    *value = result;
    return 0;
}

static int parse_hex(const uint8_t *text, uint32_t length, uint32_t *value)
{
    uint32_t result = 0;
    uint32_t i = 0;
    if (!text || !value) return -1;
    while (i < length && text[i] != ';' && text[i] != '\r') {
        uint32_t digit;
        if (text[i] >= '0' && text[i] <= '9') digit = (uint32_t)(text[i] - '0');
        else if (text[i] >= 'a' && text[i] <= 'f') digit = (uint32_t)(text[i] - 'a') + 10u;
        else if (text[i] >= 'A' && text[i] <= 'F') digit = (uint32_t)(text[i] - 'A') + 10u;
        else return -1;
        if (result > (0xFFFFFFFFu - digit) / 16u) return -1;
        result = result * 16u + digit;
        ++i;
    }
    if (!i) return -1;
    *value = result;
    return 0;
}

static int ascii_equal_ci(const uint8_t *a, const char *b, uint32_t length)
{
    for (uint32_t i = 0; i < length; ++i) {
        uint8_t x = a[i], y = (uint8_t)b[i];
        if (x >= 'A' && x <= 'Z') x = (uint8_t)(x + 32u);
        if (y >= 'A' && y <= 'Z') y = (uint8_t)(y + 32u);
        if (x != y) return 0;
    }
    return 1;
}

int get_http_parse_response(uint8_t *response, uint32_t response_size,
                            uint32_t *body_offset, uint32_t *body_size)
{
    uint32_t header_end = 0, status = 0, content_length = 0;
    uint32_t p;
    int has_content_length = 0, chunked = 0;
    if (!response || !body_offset || !body_size || response_size < 12u) return -1;
    for (p = 0; p + 3u < response_size; ++p) {
        if (response[p] == '\r' && response[p + 1u] == '\n' &&
            response[p + 2u] == '\r' && response[p + 3u] == '\n') {
            header_end = p + 4u;
            break;
        }
    }
    if (!header_end || !ascii_equal_ci(response, "HTTP/", 5u)) return -1;
    p = 9u;
    while (p < response_size && response[p] >= '0' && response[p] <= '9') {
        status = status * 10u + (uint32_t)(response[p] - '0');
        ++p;
    }
    if (!status) return -1;

    p = 0;
    while (p + 1u < header_end) {
        uint32_t line = p, end = p;
        while (end + 1u < header_end && !(response[end] == '\r' && response[end + 1u] == '\n')) ++end;
        if (end + 1u >= header_end) break;
        if (end - line >= 15u && ascii_equal_ci(response + line, "Content-Length:", 15u)) {
            uint32_t v = line + 15u;
            while (v < end && (response[v] == ' ' || response[v] == '\t')) ++v;
            if (parse_decimal(response + v, end - v, &content_length) == 0)
                has_content_length = 1;
        } else if (end - line >= 18u && ascii_equal_ci(response + line, "Transfer-Encoding:", 18u)) {
            uint32_t v = line + 18u;
            while (v < end && (response[v] == ' ' || response[v] == '\t')) ++v;
            if (end - v >= 7u && ascii_equal_ci(response + v, "chunked", 7u)) chunked = 1;
        }
        p = end + 2u;
    }

    if (status < 200u || status >= 300u) return (int)status;
    *body_offset = header_end;
    *body_size = response_size - header_end;
    if (chunked) {
        uint32_t src = header_end, dst = header_end;
        for (;;) {
            uint32_t line_end = src, chunk_size;
            while (line_end + 1u < response_size &&
                   !(response[line_end] == '\r' && response[line_end + 1u] == '\n')) ++line_end;
            if (line_end + 1u >= response_size ||
                parse_hex(response + src, line_end - src, &chunk_size) != 0) return -1;
            src = line_end + 2u;
            if (!chunk_size) {
                *body_size = dst - header_end;
                return 0;
            }
            if (chunk_size > response_size - src || src + chunk_size + 2u > response_size ||
                response[src + chunk_size] != '\r' || response[src + chunk_size + 1u] != '\n') return -1;
            for (uint32_t i = 0; i < chunk_size; ++i) response[dst++] = response[src++];
            src += 2u;
        }
    }
    if (has_content_length) {
        if (content_length > *body_size) return -1;
        *body_size = content_length;
    }
    return 0;
}
