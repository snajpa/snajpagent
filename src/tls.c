/* SPDX-License-Identifier: GPL-2.0-only */
#include "tls.h"
#include "config.h"
#include "fs.h"
#include "trust.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#if SNAJPAGENT_TLS
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>
#include <psa/crypto.h>

struct snag_tls_config {
    mbedtls_ssl_config config;
    mbedtls_x509_crt cert;
    mbedtls_pk_context key;
    bool server;
};

struct snag_tls {
    mbedtls_ssl_context ssl;
    snag_socket fd;
    uint64_t deadline;
    size_t retry_size;
    short want, events;
    bool read_blocked, waiting_input;
};

static int
random_bytes(void *unused, unsigned char *p, size_t n)
{
    (void)unused;
    return snag_random_bytes(p, n);
}

static int
key_load(mbedtls_pk_context *key, const char *path)
{
    int fd = snag_open_secret_file(path);
    if (fd < 0) return -1;
    int rc = -1;
    snag_file_info st;
    struct snag_file_privacy access;
    unsigned char *pem = NULL;
    size_t size = 0u;
    if (snag_fstat(fd, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size <= 0 ||
        (uintmax_t)st.st_size >= SIZE_MAX || snag_fd_privacy(fd, &access) < 0 ||
        !access.effective_owner || !access.private_access) goto out;
    size = (size_t)st.st_size;
    pem = malloc(size + 1u);
    if (!pem) goto out;
    for (size_t at = 0u; at < size;) {
        ssize_t n = read(fd, pem + at, size - at);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) goto out;
        at += (size_t)n;
    }
    pem[size] = '\0';
    rc = mbedtls_pk_parse_key(key, pem, size + 1u, NULL, 0u, random_bytes, NULL);
out:
    if (pem) snag_secret_clear(pem, size);
    free(pem);
    (void)close(fd);
    return rc;
}

static int
trust(mbedtls_x509_crt *ca, const char *path)
{
    if (!path) path = getenv("SSL_CERT_FILE");
    if (path && *path) return mbedtls_x509_crt_parse_file(ca, path);
#ifdef SNAJPAGENT_CA_BUNDLE
    size_t length;
    unsigned char *pem = snag_trust_bundle(&length);
    if (!pem) return -1;
    int rc = mbedtls_x509_crt_parse(ca, pem, length);
    free(pem);
    return rc;
#else
    static const char *const paths[] = {
        "/etc/ssl/certs/ca-certificates.crt", "/etc/ssl/cert.pem", "/etc/pki/tls/cert.pem"};
    for (size_t i = 0u; i < sizeof(paths) / sizeof(paths[0]); ++i)
        if (!access(paths[i], R_OK)) return mbedtls_x509_crt_parse_file(ca, paths[i]);
    return -1;
#endif
}

void
snag_tls_config_free(struct snag_tls_config *cfg)
{
    if (!cfg) return;
    mbedtls_ssl_config_free(&cfg->config);
    mbedtls_x509_crt_free(&cfg->cert);
    mbedtls_pk_free(&cfg->key);
    free(cfg);
}

struct snag_tls_config *
snag_tls_config(const struct snag_config *settings, bool server)
{
    struct snag_tls_config *cfg = calloc(1u, sizeof(*cfg));
    if (!cfg) return NULL;
    cfg->server = server;
    mbedtls_ssl_config_init(&cfg->config);
    mbedtls_x509_crt_init(&cfg->cert);
    mbedtls_pk_init(&cfg->key);
    if (psa_crypto_init() != PSA_SUCCESS || mbedtls_ssl_config_defaults(&cfg->config,
            server ? MBEDTLS_SSL_IS_SERVER : MBEDTLS_SSL_IS_CLIENT,
            MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT)) goto fail;
    mbedtls_ssl_conf_rng(&cfg->config, random_bytes, NULL);
    mbedtls_ssl_conf_min_tls_version(&cfg->config, MBEDTLS_SSL_VERSION_TLS1_2);
    if (server) {
        if (!settings->tls_certificate || !settings->tls_private_key ||
            mbedtls_x509_crt_parse_file(&cfg->cert, settings->tls_certificate) ||
            key_load(&cfg->key, settings->tls_private_key) ||
            mbedtls_pk_check_pair(&cfg->cert.pk, &cfg->key, random_bytes, NULL) ||
            mbedtls_ssl_conf_own_cert(&cfg->config, &cfg->cert, &cfg->key)) goto fail;
    } else {
        if (trust(&cfg->cert, settings->irc_ca)) goto fail;
        mbedtls_ssl_conf_ca_chain(&cfg->config, &cfg->cert, NULL);
        mbedtls_ssl_conf_authmode(&cfg->config, MBEDTLS_SSL_VERIFY_REQUIRED);
    }
    return cfg;
fail:
    snag_tls_config_free(cfg);
    errno = EINVAL;
    return NULL;
}

static int
transmit(void *opaque, const unsigned char *data, size_t length)
{
    struct snag_tls *tls = opaque;
    ssize_t n = snag_socket_send(tls->fd, data, length);
    if (n >= 0) return (int)n;
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
        return MBEDTLS_ERR_SSL_WANT_WRITE;
    return MBEDTLS_ERR_NET_SEND_FAILED;
}

static int
receive(void *opaque, unsigned char *data, size_t length)
{
    struct snag_tls *tls = opaque;
    ssize_t n = snag_socket_recv(tls->fd, data, length);
    if (n >= 0) return (int)n;
    if (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR)
        return MBEDTLS_ERR_SSL_WANT_READ;
    return MBEDTLS_ERR_NET_RECV_FAILED;
}

struct snag_tls *
snag_tls_open(struct snag_tls_config *cfg, snag_socket fd, const char *hostname)
{
    struct snag_tls *tls = calloc(1u, sizeof(*tls));
    if (!tls) return NULL;
    tls->fd = fd;
    tls->want = cfg->server ? SNAG_NET_READ : SNAG_NET_WRITE;
    tls->deadline = snag_monotonic_ms() + 10000u;
    mbedtls_ssl_init(&tls->ssl);
    if (mbedtls_ssl_setup(&tls->ssl, &cfg->config) || (!cfg->server &&
            (!hostname || !*hostname || mbedtls_ssl_set_hostname(&tls->ssl, hostname)))) {
        snag_tls_close(tls);
        return NULL;
    }
    mbedtls_ssl_set_bio(&tls->ssl, tls, transmit, receive, NULL);
    return tls;
}

void
snag_tls_close(struct snag_tls *tls)
{
    if (!tls) return;
    if (!tls->deadline && !tls->retry_size) (void)mbedtls_ssl_close_notify(&tls->ssl);
    mbedtls_ssl_free(&tls->ssl);
    free(tls);
}

static bool
pending(struct snag_tls *tls)
{
    return !tls->waiting_input && (tls->events & SNAG_NET_READ) &&
           mbedtls_ssl_check_pending(&tls->ssl);
}

short
snag_tls_poll(struct snag_tls *tls, short events, int *timeout)
{
    tls->events = events;
    if (tls->deadline) {
        uint64_t now = snag_monotonic_ms();
        int left = now >= tls->deadline ? 0 : (int)(tls->deadline - now);
        if (*timeout < 0 || left < *timeout) *timeout = left;
    } else if (!tls->want && pending(tls)) *timeout = 0;
    return tls->want ? tls->want : events;
}

static short
wait_for(int rc)
{
    if (rc == MBEDTLS_ERR_SSL_WANT_READ) return SNAG_NET_READ;
    if (rc == MBEDTLS_ERR_SSL_WANT_WRITE) return SNAG_NET_WRITE;
    return 0;
}

short
snag_tls_step(struct snag_tls *tls, short events)
{
    if (events & (SNAG_NET_ERROR | SNAG_NET_INVALID | SNAG_NET_HUP)) return SNAG_NET_ERROR;
    if (tls->deadline && snag_monotonic_ms() >= tls->deadline) return SNAG_NET_ERROR;
    if (tls->want && !(events & tls->want)) return 0;
    if (tls->deadline) {
        int rc = mbedtls_ssl_handshake(&tls->ssl);
        tls->want = wait_for(rc);
        if (rc) return tls->want ? 0 : SNAG_NET_ERROR;
        tls->deadline = 0u;
        return tls->events;
    }
    if (tls->retry_size) return SNAG_NET_WRITE;
    if (tls->read_blocked) return SNAG_NET_READ;
    if (pending(tls)) events |= SNAG_NET_READ;
    return events & tls->events;
}

ssize_t
snag_tls_read(struct snag_tls *tls, void *data, size_t size)
{
    int rc = mbedtls_ssl_read(&tls->ssl, data, size);
    tls->waiting_input = rc == MBEDTLS_ERR_SSL_WANT_READ;
    tls->read_blocked = rc == MBEDTLS_ERR_SSL_WANT_WRITE;
    tls->want = tls->read_blocked ? SNAG_NET_WRITE : 0;
    if (rc >= 0) return rc;
    if (rc == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
    return snag_errno(wait_for(rc) ? EAGAIN : EIO);
}

ssize_t
snag_tls_write(struct snag_tls *tls, const void *data, size_t size)
{
    if (tls->read_blocked) return snag_errno(EAGAIN);
    /* Output can grow while a short socket write is pending. Retry only
     * the original prefix until the corresponding record is flushed. */
    if (tls->retry_size > size) return snag_errno(EIO);
    if (tls->retry_size) size = tls->retry_size;
    int rc = mbedtls_ssl_write(&tls->ssl, data, size);
    if (rc > 0) tls->waiting_input = false;
    tls->want = wait_for(rc);
    tls->retry_size = tls->want ? size : 0u;
    if (rc >= 0) return rc;
    return snag_errno(tls->want ? EAGAIN : EIO);
}

bool
snag_tls_writing(const struct snag_tls *tls)
{
    return tls && tls->retry_size;
}
#else
struct snag_tls_config *
snag_tls_config(const struct snag_config *settings, bool server)
{
    (void)settings;
    (void)server;
    errno = ENOTSUP;
    return NULL;
}
void snag_tls_config_free(struct snag_tls_config *cfg) { (void)cfg; }
struct snag_tls *
snag_tls_open(struct snag_tls_config *cfg, snag_socket fd, const char *hostname)
{
    (void)cfg;
    (void)fd;
    (void)hostname;
    return NULL;
}
void snag_tls_close(struct snag_tls *tls) { (void)tls; }
short snag_tls_poll(struct snag_tls *tls, short events, int *timeout)
{
    (void)tls;
    (void)timeout;
    return events;
}
short snag_tls_step(struct snag_tls *tls, short events)
{
    (void)tls;
    (void)events;
    return SNAG_NET_ERROR;
}
ssize_t snag_tls_read(struct snag_tls *tls, void *data, size_t size)
{
    (void)tls;
    (void)data;
    (void)size;
    return snag_errno(ENOTSUP);
}
ssize_t snag_tls_write(struct snag_tls *tls, const void *data, size_t size)
{
    (void)tls;
    (void)data;
    (void)size;
    return snag_errno(ENOTSUP);
}
bool snag_tls_writing(const struct snag_tls *tls) { (void)tls; return false; }
#endif
