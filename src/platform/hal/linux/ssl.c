/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */
#include "hal_private.h"
#include <openssl/ssl.h>
#include <openssl/err.h>
#include <stdlib.h>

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
    int ret = SSL_accept((SSL *)ssl);
    if (ret != 1) return -1;
    return 0;
}

int os_ssl_read(void *ssl, void *buf, int num) {
    int ret = SSL_read((SSL *)ssl, buf, num);
    if (ret <= 0) return -1;
    return ret;
}

int os_ssl_write(void *ssl, const void *buf, int num) {
    int ret = SSL_write((SSL *)ssl, buf, num);
    if (ret <= 0) return -1;
    return ret;
}

void os_ssl_free(void *ssl) {
    if (ssl) SSL_free((SSL *)ssl);
}

void os_ssl_ctx_free(void *ctx) {
    if (ctx) SSL_CTX_free((SSL_CTX *)ctx);
}
