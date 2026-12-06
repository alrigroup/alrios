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
#include <stddef.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/syscall.h>
#include <sys/prctl.h>
#include <errno.h>

#include "alrios/sandbox_defs.h"
#include "alrios/sandbox/mounts.h"

#define X32_SYSCALL_BIT 0x40000000

#if defined(__x86_64__)
    #define ALRIOS_AUDIT_ARCH AUDIT_ARCH_X86_64
#elif defined(__aarch64__)
    #define ALRIOS_AUDIT_ARCH AUDIT_ARCH_AARCH64
#else
    #error "Unsupported architecture for ALRIOS Seccomp Sandbox"
#endif

int alrios_sandbox_derive_app_id_ugid(const char *app_id, uint32_t *out_uid, uint32_t *out_gid) {
    if (out_uid) {
        *out_uid = 0U;
    }
    if (out_gid) {
        *out_gid = 0U;
    }
    if (!app_id || !out_uid || !out_gid) {
        return -1;
    }

    if (!alrios_mount_validate_app_id(app_id)) {
        return -1;
    }

    /* FNV-1a 64-bit hash + SplitMix64 avalanche finalizer */
    uint64_t hash = 14695981039346656037ULL;
    for (const unsigned char *p = (const unsigned char *)app_id; *p != '\0'; ++p) {
        hash ^= (uint64_t)(*p);
        hash *= 1099511628211ULL;
    }

    hash ^= hash >> 30;
    hash *= 0xbf58476d1ce4e5b9ULL;
    hash ^= hash >> 27;
    hash *= 0x94d049bb133111ebULL;
    hash ^= hash >> 31;

    uint32_t uid = (uint32_t)(ALRIOS_APP_UID_MIN + (hash % (uint64_t)ALRIOS_APP_UID_RANGE));
    if (uid < ALRIOS_APP_UID_MIN || uid > ALRIOS_APP_UID_MAX) {
        return -1;
    }

    *out_uid = uid;
    *out_gid = uid;
    return 0;
}

int alrios_sandbox_apply_seccomp(void) {
    if (prctl(PR_SET_DUMPABLE, 0, 0, 0, 0) != 0) {
        return ALRIOS_SANDBOX_ERR_PRCTL_FAIL;
    }
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0) {
        return ALRIOS_SANDBOX_ERR_PRCTL_FAIL;
    }

    struct sock_filter filter[] = {
        /* [0] Architecture Verification */
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (offsetof(struct seccomp_data, arch))),
        BPF_JUMP(BPF_JMP | BPF_K | BPF_JEQ, ALRIOS_AUDIT_ARCH, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),

        /* [3] Load Syscall Number */
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (offsetof(struct seccomp_data, nr))),

        #if defined(__x86_64__)
        /* Block x32 ABI calls */
        BPF_JUMP(BPF_JMP | BPF_K | BPF_JGE, X32_SYSCALL_BIT, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        #endif

        /* BLACKLISTED HIGH HAZARD SYSCALLS (Instant Kill) */
        BPF_JUMP(BPF_JMP | BPF_K | BPF_JEQ, SYS_ptrace, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),

        BPF_JUMP(BPF_JMP | BPF_K | BPF_JEQ, SYS_process_vm_readv, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),

        BPF_JUMP(BPF_JMP | BPF_K | BPF_JEQ, SYS_process_vm_writev, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),

        BPF_JUMP(BPF_JMP | BPF_K | BPF_JEQ, SYS_kexec_load, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),

        #ifdef SYS_kexec_file_load
        BPF_JUMP(BPF_JMP | BPF_K | BPF_JEQ, SYS_kexec_file_load, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        #endif

        BPF_JUMP(BPF_JMP | BPF_K | BPF_JEQ, SYS_mount, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),

        BPF_JUMP(BPF_JMP | BPF_K | BPF_JEQ, SYS_umount2, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),

        BPF_JUMP(BPF_JMP | BPF_K | BPF_JEQ, SYS_unshare, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),

        #ifdef SYS_setns
        BPF_JUMP(BPF_JMP | BPF_K | BPF_JEQ, SYS_setns, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        #endif

        BPF_JUMP(BPF_JMP | BPF_K | BPF_JEQ, SYS_pivot_root, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),

        BPF_JUMP(BPF_JMP | BPF_K | BPF_JEQ, SYS_chroot, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),

        BPF_JUMP(BPF_JMP | BPF_K | BPF_JEQ, SYS_reboot, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),

        #ifdef SYS_bpf
        BPF_JUMP(BPF_JMP | BPF_K | BPF_JEQ, SYS_bpf, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        #endif

        #ifdef SYS_init_module
        BPF_JUMP(BPF_JMP | BPF_K | BPF_JEQ, SYS_init_module, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        #endif

        #ifdef SYS_finit_module
        BPF_JUMP(BPF_JMP | BPF_K | BPF_JEQ, SYS_finit_module, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        #endif

        #ifdef SYS_delete_module
        BPF_JUMP(BPF_JMP | BPF_K | BPF_JEQ, SYS_delete_module, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        #endif

        /* RAW & PACKET NETWORK DENIAL */
        BPF_JUMP(BPF_JMP | BPF_K | BPF_JEQ, SYS_socket, 0, 5),

        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, (offsetof(struct seccomp_data, args[0]))),
        BPF_JUMP(BPF_JMP | BPF_K | BPF_JEQ, 16, 0, 1), /* Block AF_NETLINK */
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EACCES & SECCOMP_RET_DATA)),
        BPF_JUMP(BPF_JMP | BPF_K | BPF_JEQ, 17, 0, 1), /* Block AF_PACKET */
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | (EACCES & SECCOMP_RET_DATA)),

        /* Default: Allow (filesystem and compiler execution further restricted by Landlock + UID) */
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)
    };

    struct sock_fprog prog = {
        .len = (unsigned short)(sizeof(filter) / sizeof(filter[0])),
        .filter = filter,
    };

    if (prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &prog) != 0) {
        return ALRIOS_SANDBOX_ERR_SECCOMP_FAIL;
    }

    return ALRIOS_SANDBOX_OK;
}
