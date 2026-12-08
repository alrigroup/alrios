/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */
#ifndef AROS_HAL_H
#define AROS_HAL_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

int ar_file_create(const char *directory, const char *filename, const char *content);
int ar_file_delete(const char *path);
int ar_file_exists(const char *path);

#define AR_PROCESS_FLAG_SEARCH_PATH       (1U << 0)
#define AR_PROCESS_FLAG_NEW_GROUP         (1U << 1)
#define AR_PROCESS_FLAG_DETACHED          (1U << 2)
#define AR_PROCESS_FLAG_NULL_STDIO        (1U << 3)
#define AR_PROCESS_FLAG_CLOSE_EXTRA_FDS   (1U << 4)
#define AR_PROCESS_FLAG_NO_NEW_PRIVS      (1U << 5)
#define AR_PROCESS_FLAG_RAW_FD            (1U << 6)
#define AR_PROCESS_FLAG_NO_DUMPABLE       (1U << 7)

#define AR_PROCESS_ISOLATION_ABI_VERSION  1U

typedef struct ar_process_isolation_opts {
    uint32_t struct_version;
    uint32_t struct_size;
    unsigned long uid;
    unsigned long gid;
    const char *const *landlock_rx_roots;
    size_t landlock_rx_count;
    const char *const *landlock_rw_roots;
    size_t landlock_rw_count;
    int require_landlock;
    int enable_seccomp;
    int drop_privileges_if_root;
    int (*apply_seccomp_fn)(void);
} ar_process_isolation_opts_t;

#define AR_PROCESS_SIGNAL_TERM 1
#define AR_PROCESS_SIGNAL_KILL 2
#define AR_PROCESS_SIGNAL_HUP  3
#define AR_PROCESS_SIGNAL_NONE 4

int ar_process_create(const char *path, char *const argv[]);
int ar_process_spawn(const char *path,
                     char *const argv[],
                     char *const envp[],
                     const char *working_directory,
                     unsigned int flags);
int ar_process_spawn_redirect(const char *path,
                             char *const argv[],
                             char *const envp[],
                             const char *working_directory,
                             unsigned int flags,
                             int stdout_fd,
                             int stderr_fd);
int ar_process_spawn_as(const char *path,
                        char *const argv[],
                        char *const envp[],
                        const char *working_directory,
                        unsigned int flags,
                        unsigned long uid,
                        unsigned long gid);
int ar_process_spawn_fd(int executable_fd,
                        char *const argv[],
                        char *const envp[],
                        unsigned int flags);
int ar_process_spawn_isolated(const char *path,
                              char *const argv[],
                              char *const envp[],
                              const char *working_directory,
                              unsigned int flags,
                              int stdout_fd,
                              int stderr_fd,
                              const ar_process_isolation_opts_t *isolation);
int ar_process_run_callback(int (*callback)(void *), void *arg);
int ar_process_wait(int pid);
int ar_process_wait_raw(int pid, int *status);
int ar_process_wait_raw_nohang(int pid, int *status);
int ar_process_wait_nohang(int pid);
int ar_process_wait_status(int pid, int *exit_code);
int ar_process_signal(int pid, int signal_kind, int process_group);
int ar_process_kill(int pid);
int ar_process_self(void);

void *ar_process_group_create(void);
int   ar_process_group_add(void *group, int pid);
int   ar_process_group_destroy(void *group);

void *ar_module_load(const char *path);
void *ar_module_sym(void *handle, const char *name);
int   ar_module_unload(void *handle);

void *ar_thread_create(void *(*fn)(void *), void *arg);
int   ar_thread_detach(void *thread);
int   ar_thread_join(void *thread);

void *ar_mutex_create(void);
int   ar_mutex_lock(void *mutex);
int   ar_mutex_unlock(void *mutex);
void  ar_mutex_destroy(void *mutex);

void *ar_cond_create(void);
int   ar_cond_signal(void *cond);
int   ar_cond_wait(void *cond, void *mutex);
void  ar_cond_destroy(void *cond);

uint64_t ar_time_ms(void);
void     ar_sleep_ms(uint32_t ms);

int  ar_socket_create(int type);
int  ar_socket_reuseaddr(int fd, int enable);
int  ar_socket_bind(int fd, const char *addr, uint16_t port);
int  ar_socket_listen(int fd, int backlog);
int  ar_socket_accept(int fd);
int  ar_socket_connect(int fd, const char *addr, uint16_t port);
int  ar_socket_send(int fd, const void *data, size_t len);
int  ar_socket_recv(int fd, void *buf, size_t len);
int  ar_socket_set_nonblock(int fd);
int  ar_socket_set_recv_timeout(int fd, int timeout_ms);
int  ar_socket_set_timeouts(int fd, int timeout_sec);
void ar_socket_close(int fd);

int  ar_fs_mkdir(const char *path);
int  ar_fs_rmdir(const char *path);
int  ar_fs_exists(const char *path);
int  ar_fs_restrict_to_paths(const char *const *read_roots,
                            size_t read_count,
                            const char *const *write_roots,
                            size_t write_count);
int  ar_fs_restrict_app(const char *const *rx_roots,
                        size_t rx_count,
                        const char *const *rw_noexec_roots,
                        size_t rw_count,
                        int fail_if_unsupported);

int  ar_process_enable_noexec_confinement(void);

void *ar_mem_alloc(size_t size);
void  ar_mem_free(void *ptr);

void *ar_ssl_ctx_create(int is_server);
int   ar_ssl_ctx_use_certificate(void *ctx, const char *cert_path, const char *key_path);
int   ar_ssl_ctx_add_sni_cert(void *ctx, const char *domain, const char *cert_path, const char *key_path);
void *ar_ssl_new(void *ctx, int fd);
int   ar_ssl_handshake(void *ssl);
int   ar_ssl_read(void *ssl, void *buf, int num);
int   ar_ssl_write(void *ssl, const void *buf, int num);
void  ar_ssl_free(void *ssl);
void  ar_ssl_ctx_free(void *ctx);

#define AR_EVENT_READ  1
#define AR_EVENT_WRITE 2
#define AR_EVENT_ERROR 4

typedef struct ArPoll ArPoll;

typedef struct {
    int fd;
    int events;
    void *user_data;
} ArPollEvent;

ArPoll *ar_poll_create(void);
int     ar_poll_add(ArPoll *p, int fd, int events, void *user_data);
int     ar_poll_mod(ArPoll *p, int fd, int events);
void    ar_poll_remove(ArPoll *p, int fd);
int     ar_poll_wait(ArPoll *p, ArPollEvent *events, int max_events, int timeout_ms);
void    ar_poll_destroy(ArPoll *p);

/* SPEC-01: Extensões da AROS HAL (Zero-Copy, Concorrência, EventFD, MemFD, kTLS/ALPN) */
#define AROS_HAL_IO_ABI_VERSION 1U

typedef struct ar_iovec {
    const void *iov_base;
    size_t      iov_len;
} ar_iovec_t;

/* Concorrência e Sockets Avançados */
int     ar_cpu_online_count(void);
int     ar_socket_reuseport(int fd, int enable);
int     ar_socket_set_nodelay(int fd, int enable);
int     ar_socket_set_cork(int fd, int enable);
ssize_t ar_socket_writev(int fd, const ar_iovec_t *iov, int iovcnt);
ssize_t ar_socket_sendfile(int out_fd, int in_fd, uint64_t *offset, size_t count);

/* Event Notification (acordar ArPoll a partir de Business Workers sem busy-wait) */
int     ar_eventfd_create(void);
int     ar_eventfd_notify(int evfd);
int     ar_eventfd_drain(int evfd);

/* Memória Compartilhada Imutável Selada no Kernel (Opção C Zero-Copy) */
#define AR_MEMFD_SEAL_ALL_IMMUTABLE 0x01U
int     ar_memfd_create_sealed(const char *name, const void *data, size_t len);
int     ar_memfd_verify_immutable(int fd, uint64_t *out_size);

/* TLS Moderno: ALPN (HTTP/2), kTLS + Zero-Copy SSL_sendfile */
int     ar_ssl_ctx_enable_ktls(void *ctx);
int     ar_ssl_ctx_set_alpn_server(void *ctx, const uint8_t *protos, size_t protos_len);
void    ar_ssl_get_alpn_selected(void *ssl, const uint8_t **out_proto, size_t *out_len);
int     ar_ssl_ktls_send_active(void *ssl);
ssize_t ar_ssl_sendfile(void *ssl, int in_fd, uint64_t offset, size_t count);

/* Extensões D2: Peer IP & Positioned Read */
int     ar_socket_get_peer_ip(int fd, char *out_ip, size_t cap);
ssize_t ar_fd_pread(int fd, void *buf, size_t count, uint64_t offset);

#endif
