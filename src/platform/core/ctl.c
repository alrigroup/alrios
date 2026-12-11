/*
 * Copyright (c) 2026 ALRIGROUP and its affiliates.
 * Engineered and maintained by ALRI Development.
 *
 * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
 * found in the LICENSE file in the root directory of this source tree
 * and at: https://github.com/alrigroup/licenses
 */
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic ignored "-Wformat-truncation"
#endif

#include "ctl.h"
#include "loader.h"
#include "hotreload.h"
#include <alrios/platform/ar_ipc.h>
#include <alrios/platform/ar_kernel.h>
#include <alrios/platform/aros_hal.h>
#include "log.h"
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdint.h>
#include <errno.h>

static int ctl_server_fd = -1;
static volatile int ctl_running = 0;

static void send_result(int fd, int ok, const char *msg) {
    ar_ipc_send_frame(fd, ok ? IPC_RESPONSE : IPC_ERROR, msg, (uint32_t)strlen(msg) + 1);
}

static int failure_exit_code(const char *stage) {
    if (!stage) return 3;
    if (strcmp(stage, "NOT_FOUND") == 0) return 2;
    if (strcmp(stage, "POLICY") == 0) return 4;
    return 3;
}

static void send_start_failure(int fd, const char *app) {
    char stage[32] = {0};
    char detail[256] = {0};
    int error_code = 0;
    char msg[768];

    if (loader_get_app_failure(app, stage, sizeof(stage), &error_code,
                               detail, sizeof(detail)) != 0) {
        snprintf(msg, sizeof(msg),
                 "code=2 stage=NOT_FOUND errno=ENOENT detail=app '%s' is not registered",
                 app);
        send_result(fd, 0, msg);
        return;
    }

    snprintf(msg, sizeof(msg),
             "code=%d stage=%s errno=%d (%s) detail=%s hint=\"alrios doctor %s; alrios logs %s --stderr\"",
             failure_exit_code(stage), stage, error_code,
             strerror(error_code > 0 ? error_code : 0),
             detail[0] ? detail : "unknown failure", app, app);
    send_result(fd, 0, msg);
}

static void handle_frame(int fd, int type, const unsigned char *payload, uint32_t len) {
    char name[128];
    name[0] = '\0';
    if (payload && len > 0) {
        uint32_t n = len;
        if (n >= sizeof(name)) n = sizeof(name) - 1;
        memcpy(name, payload, n);
        name[n] = '\0';
    }

    switch (type) {
        case IPC_CTL_PING:
            send_result(fd, 1, "pong");
            break;

        case IPC_CTL_LIST: {
            loader_reap_apps();
            char list[AR_IPC_BUF_SIZE];
            list[0] = '\0';
            int n = loader_list_apps(list, sizeof(list));
            if (n <= 0) n = 1;
            ar_ipc_send_frame(fd, IPC_RESPONSE, list, (uint32_t)n);
            break;
        }

        case IPC_CTL_START:
            if (!name[0]) { send_result(fd, 0, "code=2 stage=NOT_FOUND detail=missing app name"); break; }
            if (loader_start_app(name) == 0) send_result(fd, 1, "ok");
            else send_start_failure(fd, name);
            break;

        case IPC_CTL_STOP:
            if (!name[0]) { send_result(fd, 0, "code=2 stage=NOT_FOUND detail=missing app name"); break; }
            if (loader_stop_app(name) == 0) {
                send_result(fd, 1, "ok");
            } else {
                char st[64];
                if (loader_status_app(name, st, sizeof(st)) != 0)
                    send_result(fd, 0, "code=2 stage=NOT_FOUND detail=app is not registered");
                else
                    send_result(fd, 0, "code=3 stage=STOP detail=stop failed");
            }
            break;

        case IPC_CTL_RESTART:
            if (!name[0]) { send_result(fd, 0, "code=2 stage=NOT_FOUND detail=missing app name"); break; }
            if (loader_restart_app(name) == 0) send_result(fd, 1, "ok");
            else send_start_failure(fd, name);
            break;

        case IPC_CTL_STATUS: {
            if (!name[0]) { send_result(fd, 0, "code=2 stage=NOT_FOUND detail=missing app name"); break; }
            char st[64];
            if (loader_status_app(name, st, sizeof(st)) == 0)
                ar_ipc_send_frame(fd, IPC_RESPONSE, st, (uint32_t)strlen(st) + 1);
            else
                send_result(fd, 0, "code=2 stage=NOT_FOUND detail=app is not registered");
            break;
        }

        case IPC_CTL_STATUS_DETAIL: {
            if (!name[0]) { send_result(fd, 0, "code=2 stage=NOT_FOUND detail=missing app name"); break; }
            char detail[2048];
            if (loader_status_detail_app(name, detail, sizeof(detail)) == 0)
                ar_ipc_send_frame(fd, IPC_RESPONSE, detail, (uint32_t)strlen(detail) + 1);
            else
                send_result(fd, 0, "code=2 stage=NOT_FOUND detail=app is not registered");
            break;
        }

        case IPC_CTL_DOCTOR: {
            if (!name[0]) { send_result(fd, 0, "code=2 stage=NOT_FOUND detail=missing app name"); break; }
            char report[8192];
            char st[64];
            if (loader_status_app(name, st, sizeof(st)) != 0) {
                send_result(fd, 0, "code=2 stage=NOT_FOUND detail=app is not registered");
                break;
            }
            (void)loader_doctor_app(name, report, sizeof(report));
            ar_ipc_send_frame(fd, IPC_RESPONSE, report, (uint32_t)strlen(report) + 1);
            break;
        }

        case IPC_CTL_POWER_RELOAD:
            loader_power_reload();
            send_result(fd, 1, "ok");
            break;

        case IPC_CTL_REFRESH:
            loader_refresh();
            send_result(fd, 1, "ok");
            break;

        case IPC_DEPLOY_SUBMIT: {
            char log_buf[512] = {0};
            char *newline = strchr(name, '\n');
            char pkg_path[1024] = {0};
            if (newline) {
                *newline = '\0';
                snprintf(pkg_path, sizeof(pkg_path), "%s", newline + 1);
            } else {
                char apps_dir[1024];
                loader_get_apps_dir(apps_dir, sizeof(apps_dir));
                snprintf(pkg_path, sizeof(pkg_path), "%s/%s.arapp", apps_dir, name);
            }
            int ret = ar_hotreload_deploy(name, pkg_path, log_buf, sizeof(log_buf));
            send_result(fd, ret == 0 ? 1 : 0, log_buf);
            break;
        }

        case IPC_ROUTE_SWAP: {
            char status_buf[512] = {0};
            ar_hotreload_status(name, status_buf, sizeof(status_buf));
            send_result(fd, 1, status_buf);
            break;
        }

        case IPC_CTL_POWER_OFF:
            send_result(fd, 1, "bye");
            ar_sleep_ms(100);
            ar_shutdown();
            exit(0);
            break;

        default:
            send_result(fd, 0, "unknown");
            break;
    }
}

static void *client_handler_loop(void *arg) {
    int client_fd = (int)(intptr_t)arg;
    unsigned char buf[AR_IPC_BUF_SIZE];
    int type;

    while (ctl_running) {
        uint32_t len = sizeof(buf);
        if (ar_ipc_recv_frame(client_fd, &type, buf, &len) < 0)
            break;
        handle_frame(client_fd, type, buf, len);
    }

    ar_socket_close(client_fd);
    return NULL;
}

static void *accept_loop(void *arg) {
    (void)arg;
    while (ctl_running) {
        int client_fd = ar_socket_accept(ctl_server_fd);
        if (client_fd < 0) {
            if (!ctl_running) break;
            ar_sleep_ms(50);
            continue;
        }
        if (ar_socket_set_timeouts(client_fd, 5) != 0) {
            ar_socket_close(client_fd);
            continue;
        }
        void *th = ar_thread_create(client_handler_loop, (void *)(intptr_t)client_fd);
        if (th) ar_thread_detach(th);
    }
    return NULL;
}

int ctl_start(void) {
    ar_hotreload_init();
    ctl_server_fd = ar_ipc_server_start(AR_CTL_PORT);
    if (ctl_server_fd < 0) {
        alri_printf("  " RED "x" RST " Control channel bind 127.0.0.1:%d failed\n", AR_CTL_PORT);
        return -1;
    }
    ctl_running = 1;
    void *th = ar_thread_create(accept_loop, NULL);
    if (th) ar_thread_detach(th);
    alri_printf("  " GRN "✓" RST " Control channel on " CYN "127.0.0.1:%d" RST "\n", AR_CTL_PORT);
    return 0;
}

void ctl_stop(void) {
    ctl_running = 0;
    if (ctl_server_fd >= 0)
        ar_ipc_server_stop(ctl_server_fd);
    ctl_server_fd = -1;
}
