/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */
#include <alrios/platform/aros_hal.h>
#include "hal_private.h"
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

static int ssl_init_done = 0;

static void ssl_ensure_init(void) {
    if (!ssl_init_done) {
        SSL_load_error_strings();
        OpenSSL_add_ssl_algorithms();
        ssl_init_done = 1;
    }
}

void *os_ssl_ctx_create(int is_server) {
    ssl_ensure_init();
    const SSL_METHOD *method = is_server ? TLS_server_method() : TLS_client_method();
    SSL_CTX *ctx = SSL_CTX_new(method);
    if (!ctx) return NULL;
    SSL_CTX_set_min_proto_version(ctx, TLS1_2_VERSION);
    SSL_CTX_set_options(ctx, SSL_OP_NO_COMPRESSION | SSL_OP_CIPHER_SERVER_PREFERENCE | SSL_OP_NO_RENEGOTIATION);
    SSL_CTX_set_cipher_list(ctx, "ECDHE-ECDSA-AES128-GCM-SHA256:ECDHE-RSA-AES128-GCM-SHA256:ECDHE-ECDSA-AES256-GCM-SHA384:ECDHE-RSA-AES256-GCM-SHA384:ECDHE-ECDSA-CHACHA20-POLY1305:ECDHE-RSA-CHACHA20-POLY1305:DHE-RSA-AES128-GCM-SHA256:DHE-RSA-AES256-GCM-SHA384:HIGH:!aNULL:!eNULL:!EXPORT:!DES:!MD5:!PSK:!RC4:!SSLv3");
    return ctx;
}

#include <string.h>
#include <strings.h>

#define AR_MAX_SNI_CERTS 64

typedef struct {
    SSL_CTX *default_ctx;
    char domain[256];
    SSL_CTX *sni_ctx;
} ar_sni_entry_t;

static ar_sni_entry_t g_sni_entries[AR_MAX_SNI_CERTS];
static int g_sni_count = 0;

static int sni_domain_matches(const char *pattern, const char *host) {
    if (!pattern || !host) return 0;
    if (strcasecmp(pattern, host) == 0) return 1;
    size_t plen = strlen(pattern);
    size_t hlen = strlen(host);
    /* Match subdomains: pattern "alri.dev" matches "arsynth.alri.dev" */
    if (hlen > plen + 1 && host[hlen - plen - 1] == '.' &&
        strcasecmp(host + (hlen - plen), pattern) == 0) {
        return 1;
    }
    return 0;
}

static int sni_servername_cb(SSL *ssl, int *al, void *arg) {
    (void)al;
    SSL_CTX *default_ctx = (SSL_CTX *)arg;
    const char *servername = SSL_get_servername(ssl, TLSEXT_NAMETYPE_host_name);
    if (!servername || !servername[0]) return SSL_TLSEXT_ERR_NOACK;
    for (int i = 0; i < g_sni_count; i++) {
        if (g_sni_entries[i].default_ctx == default_ctx &&
            sni_domain_matches(g_sni_entries[i].domain, servername)) {
            SSL_set_SSL_CTX(ssl, g_sni_entries[i].sni_ctx);
            return SSL_TLSEXT_ERR_OK;
        }
    }
    return SSL_TLSEXT_ERR_NOACK;
}

int os_ssl_ctx_use_certificate(void *ctx, const char *cert_path, const char *key_path) {
    SSL_CTX *c = (SSL_CTX *)ctx;
    if (SSL_CTX_use_certificate_file(c, cert_path, SSL_FILETYPE_PEM) != 1)
        return -1;
    if (SSL_CTX_use_PrivateKey_file(c, key_path, SSL_FILETYPE_PEM) != 1)
        return -1;
    if (SSL_CTX_check_private_key(c) != 1)
        return -1;
    return 0;
}

int os_ssl_ctx_add_sni_cert(void *ctx, const char *domain, const char *cert_path, const char *key_path) {
    SSL_CTX *default_ctx = (SSL_CTX *)ctx;
    if (!default_ctx || !domain || !domain[0] || !cert_path || !key_path) return -1;
    if (g_sni_count >= AR_MAX_SNI_CERTS) return -1;

    SSL_CTX *sni_ctx = (SSL_CTX *)os_ssl_ctx_create(1);
    if (!sni_ctx) return -1;
    if (os_ssl_ctx_use_certificate(sni_ctx, cert_path, key_path) != 0) {
        SSL_CTX_free(sni_ctx);
        return -1;
    }
    SSL_CTX_set_options(sni_ctx, SSL_CTX_get_options(default_ctx));

    ar_sni_entry_t *e = &g_sni_entries[g_sni_count++];
    e->default_ctx = default_ctx;
    snprintf(e->domain, sizeof(e->domain), "%s", domain);
    e->sni_ctx = sni_ctx;

    SSL_CTX_set_tlsext_servername_callback(default_ctx, sni_servername_cb);
    SSL_CTX_set_tlsext_servername_arg(default_ctx, default_ctx);
    return 0;
}

void *os_ssl_new(void *ctx, int fd) {
    SSL *ssl = SSL_new((SSL_CTX *)ctx);
    if (!ssl) return NULL;
    SSL_set_fd(ssl, fd);
    return ssl;
}

int os_ssl_handshake(void *ssl) {
    if (!ssl) return -1;
    int ret = SSL_accept((SSL *)ssl);
    if (ret == 1) return 0;
    int err = SSL_get_error((SSL *)ssl, ret);
    if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
        errno = EAGAIN;
    }
    return -1;
}

int os_ssl_read(void *ssl, void *buf, int num) {
    if (!ssl || !buf || num <= 0) return -1;
    int ret = SSL_read((SSL *)ssl, buf, num);
    if (ret > 0) return ret;
    int err = SSL_get_error((SSL *)ssl, ret);
    if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
        errno = EAGAIN;
        return -EAGAIN;
    }
    if (err == SSL_ERROR_ZERO_RETURN) {
        return 0;
    }
    return -1;
}

int os_ssl_write(void *ssl, const void *buf, int num) {
    if (!ssl || !buf || num <= 0) return -1;
    int ret = SSL_write((SSL *)ssl, buf, num);
    if (ret > 0) return ret;
    int err = SSL_get_error((SSL *)ssl, ret);
    if (err == SSL_ERROR_WANT_READ || err == SSL_ERROR_WANT_WRITE) {
        errno = EAGAIN;
        return -EAGAIN;
    }
    return -1;
}

void os_ssl_free(void *ssl) {
    if (ssl) SSL_free((SSL *)ssl);
}

void os_ssl_ctx_free(void *ctx) {
    if (ctx) SSL_CTX_free((SSL_CTX *)ctx);
}

int ar_ssl_ctx_enable_ktls(void *ctx) {
    if (!ctx) return -1;
#ifdef SSL_OP_ENABLE_KTLS
    uint64_t opts = (uint64_t)SSL_CTX_set_options((SSL_CTX *)ctx, SSL_OP_ENABLE_KTLS);
    if ((uint64_t)SSL_OP_ENABLE_KTLS != 0U && (opts & (uint64_t)SSL_OP_ENABLE_KTLS) == 0U) {
        return -1;
    }
    return 0;
#else
    return -1;
#endif
}

typedef struct {
    _Atomic uint32_t refcnt;
    uint8_t         *protos;
    size_t           protos_len;
} ar_alpn_cfg_t;

static int ar_alpn_ex_idx = -1;
static pthread_once_t ar_alpn_ex_once = PTHREAD_ONCE_INIT;
static pthread_mutex_t ar_alpn_lock = PTHREAD_MUTEX_INITIALIZER;

static void ar_alpn_cfg_release(ar_alpn_cfg_t *cfg) {
    if (!cfg) return;
    if (atomic_fetch_sub_explicit(&cfg->refcnt, 1U, memory_order_acq_rel) == 1U) {
        free(cfg->protos);
        free(cfg);
    }
}

static void ar_alpn_cfg_free(void *parent, void *ptr, CRYPTO_EX_DATA *ad,
                             int idx, long argl, void *argp) {
    (void)parent; (void)ad; (void)idx; (void)argl; (void)argp;
    ar_alpn_cfg_release((ar_alpn_cfg_t *)ptr);
}

static void ar_alpn_init_ex_idx(void) {
    ar_alpn_ex_idx = SSL_CTX_get_ex_new_index(0, NULL, NULL, NULL, ar_alpn_cfg_free);
}

static int ar_alpn_select_cb(SSL *ssl, const unsigned char **out, unsigned char *outlen,
                             const unsigned char *in, unsigned int inlen, void *arg) {
    (void)arg;
    SSL_CTX *ctx = SSL_get_SSL_CTX(ssl);
    ar_alpn_cfg_t *cfg = NULL;

    pthread_mutex_lock(&ar_alpn_lock);
    if (ctx && ar_alpn_ex_idx >= 0) {
        cfg = (ar_alpn_cfg_t *)SSL_CTX_get_ex_data(ctx, ar_alpn_ex_idx);
        if (cfg) {
            atomic_fetch_add_explicit(&cfg->refcnt, 1U, memory_order_relaxed);
        }
    }
    pthread_mutex_unlock(&ar_alpn_lock);

    if (!cfg || !cfg->protos || cfg->protos_len == 0) {
        ar_alpn_cfg_release(cfg);
        return SSL_TLSEXT_ERR_NOACK;
    }
    const unsigned char *selected = NULL;
    unsigned char selected_len = 0;
    int sel = SSL_select_next_proto((unsigned char **)&selected, &selected_len,
                                    cfg->protos, (unsigned int)cfg->protos_len,
                                    in, inlen);
    if (sel == OPENSSL_NPN_NEGOTIATED && selected && selected_len > 0) {
        const unsigned char *in_match = NULL;
        unsigned int pos = 0;
        while (pos < inlen) {
            unsigned char plen = in[pos];
            if (plen == 0 || (unsigned int)plen > inlen - pos - 1U) break;
            if (plen == selected_len && memcmp(&in[pos + 1U], selected, plen) == 0) {
                in_match = &in[pos + 1U];
                break;
            }
            pos += 1U + (unsigned int)plen;
        }
        ar_alpn_cfg_release(cfg);
        if (in_match) {
            *out = in_match;
            *outlen = selected_len;
            return SSL_TLSEXT_ERR_OK;
        }
    } else {
        ar_alpn_cfg_release(cfg);
    }
    *out = NULL;
    *outlen = 0;
    return SSL_TLSEXT_ERR_NOACK;
}

int ar_ssl_ctx_set_alpn_server(void *ctx, const uint8_t *protos, size_t protos_len) {
    if (!ctx || !protos || protos_len == 0 || protos_len > 65535U) {
        return -1;
    }

    /* Validate RFC 7301 ALPN wire-format: [len][bytes]... */
    size_t pos = 0;
    while (pos < protos_len) {
        uint8_t plen = protos[pos];
        if (plen == 0 || (size_t)plen > protos_len - pos - 1U) {
            return -1;
        }
        pos += 1U + (size_t)plen;
    }

    pthread_once(&ar_alpn_ex_once, ar_alpn_init_ex_idx);
    if (ar_alpn_ex_idx < 0) return -1;

    ar_alpn_cfg_t *cfg = (ar_alpn_cfg_t *)malloc(sizeof(ar_alpn_cfg_t));
    if (!cfg) return -1;
    cfg->protos = (uint8_t *)malloc(protos_len);
    if (!cfg->protos) {
        free(cfg);
        return -1;
    }
    memcpy(cfg->protos, protos, protos_len);
    cfg->protos_len = protos_len;
    atomic_init(&cfg->refcnt, 1U);

    pthread_mutex_lock(&ar_alpn_lock);
    ar_alpn_cfg_t *old = (ar_alpn_cfg_t *)SSL_CTX_get_ex_data((SSL_CTX *)ctx, ar_alpn_ex_idx);
    if (SSL_CTX_set_ex_data((SSL_CTX *)ctx, ar_alpn_ex_idx, cfg) != 1) {
        pthread_mutex_unlock(&ar_alpn_lock);
        free(cfg->protos);
        free(cfg);
        return -1;
    }
    SSL_CTX_set_alpn_select_cb((SSL_CTX *)ctx, ar_alpn_select_cb, NULL);
    pthread_mutex_unlock(&ar_alpn_lock);

    ar_alpn_cfg_release(old);
    return 0;
}

void ar_ssl_get_alpn_selected(void *ssl, const uint8_t **out_proto, size_t *out_len) {
    if (out_proto) *out_proto = NULL;
    if (out_len) *out_len = 0;
    if (!ssl || !out_proto || !out_len) return;
    unsigned int len = 0;
    SSL_get0_alpn_selected((const SSL *)ssl, out_proto, &len);
    *out_len = (size_t)len;
}

int ar_ssl_ktls_send_active(void *ssl) {
    if (!ssl) return 0;
#ifdef BIO_get_ktls_send
    BIO *wbio = SSL_get_wbio((const SSL *)ssl);
    return (wbio && BIO_get_ktls_send(wbio)) ? 1 : 0;
#else
    return 0;
#endif
}

ssize_t ar_ssl_sendfile(void *ssl, int in_fd, uint64_t offset, size_t count) {
    if (!ssl || in_fd < 0 || offset > (uint64_t)INT64_MAX) {
        errno = EINVAL;
        return -1;
    }
#ifdef BIO_get_ktls_send
    return SSL_sendfile((SSL *)ssl, in_fd, (off_t)offset, count, 0);
#else
    (void)count;
    return -1;
#endif
}
