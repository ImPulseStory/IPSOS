/* IPSOS TLS client adapter for Mbed TLS 4.1.2.
 * Mbed TLS is linked into network-aware applications, never into the kernel.
 */
#define MBEDTLS_CONFIG_FILE "mbedtls/mbedtls_config.h"
#define TF_PSA_CRYPTO_CONFIG_FILE "psa/crypto_config.h"
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#include <mbedtls/platform.h>
#include <mbedtls/platform_util.h>
#include <mbedtls/platform_time.h>
#include <mbedtls/error.h>
#include <psa/crypto.h>

#include "tls_client.h"
#include "../../include/net.h"
#include "../../include/cpu.h"
#include "../../include/task.h"
#include "../../include/stdio.h"
#include "../../include/stdlib.h"
#include "../../include/string.h"
#include "../../include/time.h"
#include <stdint.h>
#include <stddef.h>

#define IPSOS_CA_FILE "/etc/ssl/certs/ca-certificates.crt"
#define IPSOS_CA_MAX_BYTES (384u * 1024u)
#define IPSOS_TLS_IO_TIMEOUT_MS 3000u
#define IPSOS_TLS_HANDSHAKE_TIMEOUT_MS 20000u

typedef struct {
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config config;
    mbedtls_x509_crt ca;
    int ssl_ready;
    int config_ready;
    int ca_ready;
    int active;
} ips_tls_state_t;

static ips_tls_state_t tls_state;
static int psa_ready;
static char tls_error[112] = "TLS is not connected";
static uint32_t tls_io_timeout_ms = IPSOS_TLS_IO_TIMEOUT_MS;
static uint64_t tls_handshake_deadline_ms;

static void ips_tls_set_error(const char *message)
{
    size_t n = message ? strlen(message) : 0u;
    if (n >= sizeof(tls_error)) n = sizeof(tls_error) - 1u;
    if (n) memcpy(tls_error, message, n);
    tls_error[n] = '\0';
}

/* TF-PSA-Crypto calls this only because MBEDTLS_PSA_DRIVER_GET_ENTROPY is
   enabled. RDRAND is used as the sole entropy source; failure is fatal. */
int mbedtls_platform_get_entropy(psa_driver_get_entropy_flags_t flags,
                                 size_t *estimate_bits,
                                 unsigned char *output, size_t output_size)
{
    size_t offset = 0;
    if (flags != PSA_DRIVER_GET_ENTROPY_FLAGS_NONE || !estimate_bits ||
        (!output && output_size != 0u))
        return (int)PSA_ERROR_NOT_SUPPORTED;

    *estimate_bits = 0;
    while (offset < output_size) {
        uint32_t word;
        size_t take = output_size - offset;
        if (!cpu_rdrand32(&word)) {
            if (output && output_size) memset(output, 0, output_size);
            /* This callback only accepts blocking flags=0. A missing hardware
               source is therefore a device failure, not a nonblocking retry. */
            return (int)PSA_ERROR_HARDWARE_FAILURE;
        }
        if (take > sizeof(word)) take = sizeof(word);
        memcpy(output + offset, &word, take);
        offset += take;
    }
    *estimate_bits = output_size * 8u;
    return (int)PSA_SUCCESS;
}

/* Mbed TLS requires a monotonic millisecond clock for internal timeouts. */
mbedtls_ms_time_t mbedtls_ms_time(void)
{
    return (mbedtls_ms_time_t)task_uptime_ms();
}

/* Certificate validity checks use the IPSOS CMOS-backed UTC clock. */
struct tm *mbedtls_platform_gmtime_r(const mbedtls_time_t *value,
                                    struct tm *result)
{
    time_t timestamp;
    struct tm *converted;
    if (!value || !result) return NULL;
    timestamp = (time_t)*value;
    converted = gmtime(&timestamp);
    if (!converted) return NULL;
    memcpy(result, converted, sizeof(*result));
    return result;
}

static int ips_tls_send(void *context, const unsigned char *buffer, size_t length)
{
    int result;
    (void)context;
    if (length > 0x7fffffffu) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    result = net_tcp_write(buffer, (uint32_t)length);
    if (result < 0) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    return result;
}

static int ips_tls_recv(void *context, unsigned char *buffer, size_t length)
{
    int result;
    uint32_t timeout_ms = tls_io_timeout_ms;
    (void)context;
    if (length > 0x7fffffffu) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;

    /* The IPSOS TCP API is blocking. Report an actual timeout to Mbed TLS
       instead of WANT_READ, which made the old handshake loop restart a
       fresh 15-second wait several times and look like a kernel hang. */
    if (tls_handshake_deadline_ms != 0u) {
        uint64_t now = task_uptime_ms();
        uint64_t remaining = tls_handshake_deadline_ms > now
                           ? tls_handshake_deadline_ms - now : 0u;
        if (remaining == 0u) return MBEDTLS_ERR_SSL_TIMEOUT;
        if (remaining < timeout_ms) timeout_ms = (uint32_t)remaining;
        if (timeout_ms == 0u) timeout_ms = 1u;
    }

    result = net_tcp_read(buffer, (uint32_t)length, timeout_ms);
    if (result == -2) return MBEDTLS_ERR_SSL_TIMEOUT;
    if (result < 0) return MBEDTLS_ERR_SSL_INTERNAL_ERROR;
    return result;
}

static void ips_tls_set_mbed_error(const char *prefix, int error_code)
{
    char description[64];
    int n;
    mbedtls_strerror(error_code, description, sizeof(description));
    n = snprintf(tls_error, sizeof(tls_error), "%s: %s (%d)",
                 prefix ? prefix : "TLS error", description, error_code);
    if (n < 0) ips_tls_set_error("TLS operation failed; error text unavailable");
    else tls_error[sizeof(tls_error) - 1u] = '\0';
}

static void ips_tls_release(void)
{
    if (tls_state.ssl_ready) {
        mbedtls_ssl_free(&tls_state.ssl);
        tls_state.ssl_ready = 0;
    }
    if (tls_state.config_ready) {
        mbedtls_ssl_config_free(&tls_state.config);
        tls_state.config_ready = 0;
    }
    if (tls_state.ca_ready) {
        mbedtls_x509_crt_free(&tls_state.ca);
        tls_state.ca_ready = 0;
    }
    tls_state.active = 0;
    tls_handshake_deadline_ms = 0u;
}

static int ips_tls_load_ca(void)
{
    FILE *file;
    long file_size;
    unsigned char *pem;
    size_t read_size;
    int result;

    file = fopen(IPSOS_CA_FILE, "rb");
    if (!file) {
        ips_tls_set_error("CA store missing: run make setup or install PEM roots");
        return -1;
    }
    if (fseek(file, 0, SEEK_END) != 0) {
        fclose(file);
        ips_tls_set_error("cannot seek CA store");
        return -1;
    }
    file_size = ftell(file);
    if (file_size <= 0 || (unsigned long)file_size > IPSOS_CA_MAX_BYTES ||
        fseek(file, 0, SEEK_SET) != 0) {
        fclose(file);
        ips_tls_set_error("CA store is empty or too large");
        return -1;
    }

    pem = (unsigned char *)malloc((size_t)file_size + 1u);
    if (!pem) {
        fclose(file);
        ips_tls_set_error("not enough memory for CA store");
        return -1;
    }
    read_size = fread(pem, 1u, (size_t)file_size, file);
    fclose(file);
    if (read_size != (size_t)file_size) {
        free(pem);
        ips_tls_set_error("cannot read complete CA store");
        return -1;
    }
    pem[read_size] = 0;

    mbedtls_x509_crt_init(&tls_state.ca);
    tls_state.ca_ready = 1;
    result = mbedtls_x509_crt_parse(&tls_state.ca, pem, read_size + 1u);
    memset(pem, 0, read_size + 1u);
    free(pem);
    if (result != 0 || tls_state.ca.raw.p == NULL) {
        ips_tls_set_error("CA store contains no usable trusted certificates");
        return -1;
    }
    return 0;
}

int ips_tls_connect(const char *hostname, uint16_t port)
{
    int result;
    time_t now;

    if (!hostname || !*hostname || port == 0u) {
        ips_tls_set_error("invalid TLS host or port");
        return -1;
    }
    if (tls_state.active)
        ips_tls_close();
    else
        ips_tls_release();
    memset(&tls_state, 0, sizeof(tls_state));

    now = time(NULL);
    if (now < (time_t)1577836800L) {
        ips_tls_set_error("system clock is unset; certificate dates cannot be checked");
        return -1;
    }
    if (!psa_ready) {
        result = psa_crypto_init();
        if (result != PSA_SUCCESS) {
            ips_tls_set_error("PSA crypto initialization failed (RDRAND unavailable?)");
            return -1;
        }
        psa_ready = 1;
    }
    if (ips_tls_load_ca() != 0) {
        ips_tls_release();
        return -1;
    }

    result = net_tcp_connect(hostname, port);
    if (result != 0) {
        ips_tls_release();
        if (result == -2) {
            ips_tls_set_error("DNS lookup failed");
            return -4;
        }
        if (result == -4) {
            ips_tls_set_error("TCP connection timed out");
            return -6;
        }
        ips_tls_set_error("TCP connection could not be established");
        return -10;
    }

    mbedtls_ssl_config_init(&tls_state.config);
    tls_state.config_ready = 1;
    result = mbedtls_ssl_config_defaults(&tls_state.config,
                                         MBEDTLS_SSL_IS_CLIENT,
                                         MBEDTLS_SSL_TRANSPORT_STREAM,
                                         MBEDTLS_SSL_PRESET_DEFAULT);
    if (result != 0) {
        ips_tls_set_mbed_error("TLS configuration failed", result);
        goto fail;
    }
    /* Only modern TLS versions are allowed. SSLv2/v3 and TLS 1.0/1.1 are
       intentionally unavailable in the Mbed TLS build configuration. */
    mbedtls_ssl_conf_min_tls_version(&tls_state.config, MBEDTLS_SSL_VERSION_TLS1_2);
    mbedtls_ssl_conf_max_tls_version(&tls_state.config, MBEDTLS_SSL_VERSION_TLS1_3);
    mbedtls_ssl_conf_authmode(&tls_state.config, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&tls_state.config, &tls_state.ca, NULL);

    mbedtls_ssl_init(&tls_state.ssl);
    tls_state.ssl_ready = 1;
    result = mbedtls_ssl_setup(&tls_state.ssl, &tls_state.config);
    if (result != 0) {
        ips_tls_set_mbed_error("TLS context setup failed", result);
        goto fail;
    }
    result = mbedtls_ssl_set_hostname(&tls_state.ssl, hostname);
    if (result != 0) {
        ips_tls_set_mbed_error("TLS SNI/hostname setup failed", result);
        goto fail;
    }
    mbedtls_ssl_set_bio(&tls_state.ssl, NULL, ips_tls_send, ips_tls_recv, NULL);

    tls_io_timeout_ms = IPSOS_TLS_IO_TIMEOUT_MS;
    tls_handshake_deadline_ms = task_uptime_ms() + IPSOS_TLS_HANDSHAKE_TIMEOUT_MS;
    /* The socket callbacks block while waiting for TCP data, so handshake()
       is driven once. Its receive callback enforces one absolute deadline. */
    result = mbedtls_ssl_handshake(&tls_state.ssl);
    tls_handshake_deadline_ms = 0u;
    if (result != 0) {
        ips_tls_set_mbed_error("TLS handshake failed", result);
        goto fail;
    }
    if (mbedtls_ssl_get_verify_result(&tls_state.ssl) != 0u) {
        ips_tls_set_error("server certificate chain or hostname verification failed");
        goto fail;
    }

    tls_state.active = 1;
    {
        const char *version = mbedtls_ssl_get_version(&tls_state.ssl);
        int n = snprintf(tls_error, sizeof(tls_error),
                         "connected with %s; peer certificate verified",
                         version ? version : "unknown TLS version");
        if (n < 0) ips_tls_set_error("TLS connected; peer certificate verified");
        else tls_error[sizeof(tls_error) - 1u] = '\0';
    }
    return 0;

fail:
    /* Release only contexts whose init functions have actually run. */
    ips_tls_release();
    net_tcp_close();
    return -1;
}

int ips_tls_write(const void *data, uint32_t length)
{
    uint32_t offset = 0;
    unsigned retries = 0;
    if (!tls_state.active || (!data && length) || length > 0x7fffffffu) return -1;
    while (offset < length) {
        int result = mbedtls_ssl_write(&tls_state.ssl,
                                      (const unsigned char *)data + offset,
                                      (size_t)(length - offset));
        if (result == MBEDTLS_ERR_SSL_WANT_READ ||
            result == MBEDTLS_ERR_SSL_WANT_WRITE) {
            if (++retries > 8u) {
                ips_tls_set_error("TLS write timed out waiting for transport");
                return -1;
            }
            task_sleep(1u);
            continue;
        }
        if (result <= 0) {
            ips_tls_set_mbed_error("TLS write failed", result);
            return -1;
        }
        retries = 0;
        offset += (uint32_t)result;
    }
    return (int)offset;
}

int ips_tls_read(void *data, uint32_t capacity, uint32_t timeout_ms)
{
    int result;
    if (!tls_state.active || (!data && capacity) || capacity == 0u) return -1;
    tls_io_timeout_ms = timeout_ms ? timeout_ms : IPSOS_TLS_IO_TIMEOUT_MS;
    result = mbedtls_ssl_read(&tls_state.ssl, (unsigned char *)data, (size_t)capacity);
    if (result == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
    if (result == MBEDTLS_ERR_SSL_TIMEOUT ||
        result == MBEDTLS_ERR_SSL_WANT_READ ||
        result == MBEDTLS_ERR_SSL_WANT_WRITE)
        return -2;
    if (result < 0) {
        ips_tls_set_mbed_error("TLS read failed or peer closed without close_notify", result);
        return -1;
    }
    return result;
}

void ips_tls_close(void)
{
    if (tls_state.active)
        (void)mbedtls_ssl_close_notify(&tls_state.ssl);
    net_tcp_close();
    ips_tls_release();
}

const char *ips_tls_last_error(void)
{
    return tls_error;
}
