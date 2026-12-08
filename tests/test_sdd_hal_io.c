/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <alrios/platform/aros_hal.h>
#include <alrios/platform/ar_ipc.h>

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#define TEST_ASSERT(cond)                                                  \
    do {                                                                   \
        if (!(cond)) {                                                     \
            fprintf(stderr, "TEST_ASSERT failed at %s:%d: %s\n",           \
                    __FILE__, __LINE__, #cond);                            \
            abort();                                                       \
        }                                                                  \
    } while (0)

static void test_abi_constants(void) {
    TEST_ASSERT(AROS_HAL_IO_ABI_VERSION == 1U);
    TEST_ASSERT(AR_IPC_MEMFD_ABI_VERSION == 1U);
    TEST_ASSERT(AR_IPC_MEMFD_MAX_SLICES == 128U);
    TEST_ASSERT(sizeof(ar_ipc_memfd_slice_t) == 216);
    TEST_ASSERT(sizeof(ar_ipc_memfd_manifest_t) == 27912);
    TEST_ASSERT(sizeof(ar_ipc_unix_upstream_reg_t) == 516);
}

static void test_cpu_and_socket_opts(void) {
    int cpus = ar_cpu_online_count();
    TEST_ASSERT(cpus >= 1);

    int sfd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    TEST_ASSERT(sfd >= 0);

    TEST_ASSERT(ar_socket_reuseport(sfd, 1) == 0);
    TEST_ASSERT(ar_socket_set_nodelay(sfd, 1) == 0);
    TEST_ASSERT(ar_socket_set_cork(sfd, 1) == 0);
    TEST_ASSERT(ar_socket_set_cork(sfd, 0) == 0);

    /* Negative tests */
    TEST_ASSERT(ar_socket_reuseport(-1, 1) == -1);
    TEST_ASSERT(ar_socket_set_nodelay(-1, 1) == -1);
    TEST_ASSERT(ar_socket_set_cork(-1, 1) == -1);

    close(sfd);
}

static void test_socket_writev(void) {
    int sv[2] = {-1, -1};
    TEST_ASSERT(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0);

    const char *p1 = "HTTP/1.1 200 OK\r\n";
    const char *p2 = "Content-Length: 2\r\n\r\n";
    const char *p3 = "OK";
    ar_iovec_t iov[3] = {
        { .iov_base = p1, .iov_len = strlen(p1) },
        { .iov_base = p2, .iov_len = strlen(p2) },
        { .iov_base = p3, .iov_len = strlen(p3) }
    };

    ssize_t written = ar_socket_writev(sv[0], iov, 3);
    ssize_t expected = (ssize_t)(strlen(p1) + strlen(p2) + strlen(p3));
    TEST_ASSERT(written == expected);

    char buf[128] = {0};
    ssize_t r = read(sv[1], buf, sizeof(buf) - 1);
    TEST_ASSERT(r == expected);
    TEST_ASSERT(strcmp(buf, "HTTP/1.1 200 OK\r\nContent-Length: 2\r\n\r\nOK") == 0);

    /* Negative tests */
    TEST_ASSERT(ar_socket_writev(-1, iov, 3) == -1);
    TEST_ASSERT(ar_socket_writev(sv[0], NULL, 3) == -1);
    TEST_ASSERT(ar_socket_writev(sv[0], iov, 0) == -1);
    TEST_ASSERT(ar_socket_writev(sv[0], iov, 1025) == -1);

    /* Heap fallback path: iovcnt > 64 */
    ar_iovec_t big_iov[65];
    for (int i = 0; i < 65; i++) {
        big_iov[i].iov_base = "A";
        big_iov[i].iov_len = 1;
    }
    TEST_ASSERT(ar_socket_writev(sv[0], big_iov, 65) == 65);
    char big_buf[65];
    TEST_ASSERT(read(sv[1], big_buf, 65) == 65);

    close(sv[0]);
    close(sv[1]);
}

static void test_eventfd(void) {
    int evfd = ar_eventfd_create();
    TEST_ASSERT(evfd >= 0);

    int flags = fcntl(evfd, F_GETFD);
    TEST_ASSERT(flags >= 0 && (flags & FD_CLOEXEC) != 0);

    TEST_ASSERT(ar_eventfd_notify(evfd) == 0);
    TEST_ASSERT(ar_eventfd_notify(evfd) == 0);
    TEST_ASSERT(ar_eventfd_drain(evfd) == 0);
    /* Drain when empty (EFD_NONBLOCK) should succeed cleanly */
    TEST_ASSERT(ar_eventfd_drain(evfd) == 0);

    /* Negative tests */
    TEST_ASSERT(ar_eventfd_notify(-1) == -1);
    TEST_ASSERT(ar_eventfd_drain(-1) == -1);

    close(evfd);
}

static void test_memfd_sealed_and_sendfile(void) {
    const char payload[] = "ALRIOS_ZERO_COPY_MEMFD_PAYLOAD_V1";
    size_t len = sizeof(payload) - 1;

    int mfd = ar_memfd_create_sealed("sdd_test_memfd", payload, len);
    TEST_ASSERT(mfd >= 0);

    int flags = fcntl(mfd, F_GETFD);
    TEST_ASSERT(flags >= 0 && (flags & FD_CLOEXEC) != 0);

    uint64_t out_sz = 0;
    TEST_ASSERT(ar_memfd_verify_immutable(mfd, &out_sz) == 0);
    TEST_ASSERT(out_sz == (uint64_t)len);

    /* Attempt to mutate sealed memfd must fail with EPERM */
    errno = 0;
    TEST_ASSERT(write(mfd, "X", 1) == -1);
    TEST_ASSERT(errno == EPERM);
    errno = 0;
    TEST_ASSERT(ftruncate(mfd, 0) == -1);
    TEST_ASSERT(errno == EPERM);

    /* Zero-copy sendfile from memfd to socketpair (non-zero offset & partial) */
    int sv[2] = {-1, -1};
    TEST_ASSERT(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0);
    uint64_t off = 7;
    size_t part_len = 9; /* "ZERO_COPY" */
    ssize_t sent = ar_socket_sendfile(sv[0], mfd, &off, part_len);
    TEST_ASSERT(sent == (ssize_t)part_len);
    TEST_ASSERT(off == 7 + part_len);

    char recv_buf[64] = {0};
    ssize_t r = read(sv[1], recv_buf, sizeof(recv_buf) - 1);
    TEST_ASSERT(r == (ssize_t)part_len);
    TEST_ASSERT(memcmp(recv_buf, payload + 7, part_len) == 0);

    /* Negative: offset > INT64_MAX */
    uint64_t bad_off = (uint64_t)INT64_MAX + 1ULL;
    TEST_ASSERT(ar_socket_sendfile(sv[0], mfd, &bad_off, 1) == -1);

    /* Negative: ar_memfd_verify_immutable on socketpair/pipe must fail */
    TEST_ASSERT(ar_memfd_verify_immutable(sv[0], &out_sz) == -1);
    int pfd[2] = {-1, -1};
    TEST_ASSERT(pipe(pfd) == 0);
    TEST_ASSERT(ar_memfd_verify_immutable(pfd[0], &out_sz) == -1);
    close(pfd[0]);
    close(pfd[1]);

    close(sv[0]);
    close(sv[1]);
    close(mfd);

    /* Empty memfd (len == 0) */
    int empty_mfd = ar_memfd_create_sealed("empty_memfd", NULL, 0);
    TEST_ASSERT(empty_mfd >= 0);
    out_sz = 999;
    TEST_ASSERT(ar_memfd_verify_immutable(empty_mfd, &out_sz) == 0);
    TEST_ASSERT(out_sz == 0);
    close(empty_mfd);

    /* Negative tests: fail-closed */
    TEST_ASSERT(ar_memfd_create_sealed("bad_null", NULL, 16) == -1);
    TEST_ASSERT(ar_memfd_verify_immutable(-1, &out_sz) == -1);

    /* Unsealed memfd must be rejected by ar_memfd_verify_immutable */
    int unsealed = memfd_create("unsealed_test", MFD_CLOEXEC | MFD_ALLOW_SEALING);
    TEST_ASSERT(unsealed >= 0);
    TEST_ASSERT(ar_memfd_verify_immutable(unsealed, &out_sz) == -1);
    TEST_ASSERT(fcntl(unsealed, F_ADD_SEALS, F_SEAL_WRITE) == 0);
    TEST_ASSERT(ar_memfd_verify_immutable(unsealed, &out_sz) == -1);
    close(unsealed);
}

static void test_ssl_ktls_alpn(void) {
    void *ctx = ar_ssl_ctx_create(1);
    TEST_ASSERT(ctx != NULL);

    /* Enabling kTLS options on SSL_CTX should succeed on modern OpenSSL */
    TEST_ASSERT(ar_ssl_ctx_enable_ktls(ctx) == 0);

    const uint8_t alpn_protos[] = { 2, 'h', '2', 8, 'h', 't', 't', 'p', '/', '1', '.', '1' };
    TEST_ASSERT(ar_ssl_ctx_set_alpn_server(ctx, alpn_protos, sizeof(alpn_protos)) == 0);
    /* Second call on same ctx must free previous ar_alpn_cfg_t without leaking */
    const uint8_t alpn_protos2[] = { 8, 'h', 't', 't', 'p', '/', '1', '.', '1' };
    TEST_ASSERT(ar_ssl_ctx_set_alpn_server(ctx, alpn_protos2, sizeof(alpn_protos2)) == 0);

    /* Negative tests */
    TEST_ASSERT(ar_ssl_ctx_enable_ktls(NULL) == -1);
    TEST_ASSERT(ar_ssl_ctx_set_alpn_server(NULL, alpn_protos, sizeof(alpn_protos)) == -1);
    TEST_ASSERT(ar_ssl_ctx_set_alpn_server(ctx, NULL, 4) == -1);
    TEST_ASSERT(ar_ssl_ctx_set_alpn_server(ctx, alpn_protos, 0) == -1);
    const uint8_t bad_alpn_zero[] = { 0, 'h', '2' };
    TEST_ASSERT(ar_ssl_ctx_set_alpn_server(ctx, bad_alpn_zero, sizeof(bad_alpn_zero)) == -1);
    const uint8_t bad_alpn_trunc[] = { 5, 'h', '2' };
    TEST_ASSERT(ar_ssl_ctx_set_alpn_server(ctx, bad_alpn_trunc, sizeof(bad_alpn_trunc)) == -1);

    const uint8_t *proto = (const uint8_t *)0x1;
    size_t plen = 99;
    ar_ssl_get_alpn_selected(NULL, &proto, &plen);
    TEST_ASSERT(proto == NULL && plen == 0);
    TEST_ASSERT(ar_ssl_ktls_send_active(NULL) == 0);
    TEST_ASSERT(ar_ssl_sendfile(NULL, -1, 0, 10) == -1);
    TEST_ASSERT(ar_ssl_sendfile((void *)0x1, 1, (uint64_t)INT64_MAX + 1ULL, 10) == -1);

    ar_ssl_ctx_free(ctx);
}

static void test_d2_hal_extensions(void) {
    /* ar_fd_pread on sealed memfd */
    const char data[] = "0123456789ABCDEF";
    int mfd = ar_memfd_create_sealed("pread_test", data, 16);
    TEST_ASSERT(mfd >= 0);

    char buf[8] = {0};
    TEST_ASSERT(ar_fd_pread(mfd, buf, 4, 10) == 4);
    TEST_ASSERT(memcmp(buf, "ABCD", 4) == 0);
    TEST_ASSERT(ar_fd_pread(mfd, buf, 0, 0) == 0);

    /* Negative ar_fd_pread */
    TEST_ASSERT(ar_fd_pread(-1, buf, 4, 0) < 0);
    TEST_ASSERT(ar_fd_pread(mfd, NULL, 4, 0) < 0);
    TEST_ASSERT(ar_fd_pread(mfd, buf, 4, (uint64_t)INT64_MAX + 1ULL) < 0);
    close(mfd);

    /* ar_socket_get_peer_ip */
    int sv[2] = {-1, -1};
    TEST_ASSERT(socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, sv) == 0);
    char ip[64] = {0};
    TEST_ASSERT(ar_socket_get_peer_ip(sv[0], ip, sizeof(ip)) == 0);
    TEST_ASSERT(strcmp(ip, "0.0.0.0") == 0);
    TEST_ASSERT(ar_socket_get_peer_ip(sv[0], NULL, sizeof(ip)) == -1);
    TEST_ASSERT(ar_socket_get_peer_ip(sv[0], ip, 0) == -1);
    TEST_ASSERT(ar_socket_get_peer_ip(-1, ip, sizeof(ip)) == -1);
    close(sv[0]);
    close(sv[1]);
}

int main(void) {
    test_abi_constants();
    test_cpu_and_socket_opts();
    test_socket_writev();
    test_eventfd();
    test_memfd_sealed_and_sendfile();
    test_ssl_ktls_alpn();
    test_d2_hal_extensions();
    printf("test_sdd_hal_io: ALL PASSED\n");
    return 0;
}
