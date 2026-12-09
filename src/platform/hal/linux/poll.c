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
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pthread.h>

#define MAX_POLL_EVENTS 256

typedef struct {
    int epfd;
    pthread_mutex_t lock;
    void **userdata_map;
    int map_capacity;
} os_poll_instance_t;

void *os_poll_create(void) {
    int epfd = epoll_create1(EPOLL_CLOEXEC);
    if (epfd < 0) return NULL;

    os_poll_instance_t *inst = (os_poll_instance_t *)calloc(1, sizeof(os_poll_instance_t));
    if (!inst) {
        close(epfd);
        return NULL;
    }

    inst->epfd = epfd;
    pthread_mutex_init(&inst->lock, NULL);
    inst->map_capacity = 2048;
    inst->userdata_map = (void **)calloc((size_t)inst->map_capacity, sizeof(void *));
    if (!inst->userdata_map) {
        close(epfd);
        pthread_mutex_destroy(&inst->lock);
        free(inst);
        return NULL;
    }

    return (void *)inst;
}

int os_poll_add(void *p, int fd, int events, void *user_data) {
    if (!p || fd < 0 || (size_t)fd >= (1U << 20)) {
        errno = EINVAL;
        return -1;
    }
    os_poll_instance_t *inst = (os_poll_instance_t *)p;

    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    if (events & AR_EVENT_READ) ev.events |= EPOLLIN;
    if (events & AR_EVENT_WRITE) ev.events |= EPOLLOUT;
    ev.data.fd = fd;

    pthread_mutex_lock(&inst->lock);
    if (fd >= inst->map_capacity) {
        size_t new_cap = (inst->map_capacity > 0) ? (size_t)inst->map_capacity : 64U;
        while ((size_t)fd >= new_cap) {
            if (new_cap >= (1U << 20)) {
                new_cap = (1U << 20);
                break;
            }
            new_cap *= 2U;
        }
        if (new_cap > SIZE_MAX / sizeof(void *)) {
            pthread_mutex_unlock(&inst->lock);
            errno = ENOMEM;
            return -1;
        }
        void **new_map = (void **)realloc(inst->userdata_map, new_cap * sizeof(void *));
        if (!new_map) {
            pthread_mutex_unlock(&inst->lock);
            return -1;
        }
        memset(new_map + inst->map_capacity, 0, (new_cap - (size_t)inst->map_capacity) * sizeof(void *));
        inst->userdata_map = new_map;
        inst->map_capacity = (int)new_cap;
    }

    if (epoll_ctl(inst->epfd, EPOLL_CTL_ADD, fd, &ev) != 0) {
        pthread_mutex_unlock(&inst->lock);
        return -1;
    }

    inst->userdata_map[fd] = user_data;
    pthread_mutex_unlock(&inst->lock);
    return 0;
}

int os_poll_mod(void *p, int fd, int events) {
    if (!p || fd < 0) return -1;
    os_poll_instance_t *inst = (os_poll_instance_t *)p;

    struct epoll_event ev;
    memset(&ev, 0, sizeof(ev));
    if (events & AR_EVENT_READ) ev.events |= EPOLLIN;
    if (events & AR_EVENT_WRITE) ev.events |= EPOLLOUT;
    ev.data.fd = fd;

    return epoll_ctl(inst->epfd, EPOLL_CTL_MOD, fd, &ev);
}

void os_poll_remove(void *p, int fd) {
    if (!p || fd < 0) return;
    os_poll_instance_t *inst = (os_poll_instance_t *)p;

    epoll_ctl(inst->epfd, EPOLL_CTL_DEL, fd, NULL);

    pthread_mutex_lock(&inst->lock);
    if (fd < inst->map_capacity) {
        inst->userdata_map[fd] = NULL;
    }
    pthread_mutex_unlock(&inst->lock);
}

int os_poll_wait(void *p, ArPollEvent *events, int max_events, int timeout_ms) {
    if (!p || !events || max_events <= 0) return -1;
    os_poll_instance_t *inst = (os_poll_instance_t *)p;

    struct epoll_event ev[MAX_POLL_EVENTS];
    int n = max_events > MAX_POLL_EVENTS ? MAX_POLL_EVENTS : max_events;
    int nfds = epoll_wait(inst->epfd, ev, n, timeout_ms);
    if (nfds <= 0) return nfds;

    pthread_mutex_lock(&inst->lock);
    for (int i = 0; i < nfds; i++) {
        int fd = ev[i].data.fd;
        events[i].fd = fd;
        events[i].events = 0;
        if (ev[i].events & (EPOLLIN | EPOLLHUP | EPOLLERR)) events[i].events |= AR_EVENT_READ;
        if (ev[i].events & EPOLLOUT) events[i].events |= AR_EVENT_WRITE;
        events[i].user_data = (fd >= 0 && fd < inst->map_capacity) ? inst->userdata_map[fd] : NULL;
    }
    pthread_mutex_unlock(&inst->lock);

    return nfds;
}

void os_poll_destroy(void *p) {
    if (!p) return;
    os_poll_instance_t *inst = (os_poll_instance_t *)p;
    close(inst->epfd);
    pthread_mutex_destroy(&inst->lock);
    free(inst->userdata_map);
    free(inst);
}

int ar_eventfd_create(void) {
    int fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    return (fd >= 0) ? fd : -1;
}

int ar_eventfd_notify(int evfd) {
    if (evfd < 0) return -1;
    uint64_t val = 1;
    ssize_t n;
    do {
        n = write(evfd, &val, sizeof(val));
    } while (n < 0 && errno == EINTR);
    if (n == (ssize_t)sizeof(val)) return 0;
    if (n < 0 && errno == EAGAIN) return 0;
    return -1;
}

int ar_eventfd_drain(int evfd) {
    if (evfd < 0) return -1;
    uint64_t val = 0;
    ssize_t n;
    do {
        n = read(evfd, &val, sizeof(val));
    } while (n < 0 && errno == EINTR);
    if (n == (ssize_t)sizeof(val)) return 0;
    if (n < 0 && errno == EAGAIN) return 0;
    return -1;
}
