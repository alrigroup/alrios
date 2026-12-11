# 📘 ALRIOS Core Architecture & Technical Reference Manual
**Canonical Document:** `DOCS.md`  
**Entity:** ALRI Development (development department of the holding alrigroup.com)  
**Classification:** Engineering Technical Book (Corporate Standard)  
**Target Version:** `v0.2.04-security-hardened`  
**Compliance Standard:** C11 (`-std=c11 -Wall -Wextra -Wpedantic -Werror -Wstrict-prototypes -D_POSIX_C_SOURCE=200809L`)  

---

## 1. Architecture Overview

**ALRIOS** is a native user-space operational platform (*user-space sovereign kernel*), Hardware Abstraction Layer (HAL) and microservices orchestrator written to the strict ISO C11 standard. It provides isolation, lifecycle and resilient supervision for the sovereign infrastructure of the ALRI holding (`arws`, `ardb`, `arcdn`, `arwe`, `arauth`).

```
                              ┌─────────────────────────────────────────┐
                              │      Supervisor & Daemon Manager        │
                              │           (arcore / ctl)                │
                              └────────────────────┬────────────────────┘
                                                   │ IPC Frame Protocol (Port 9500 / 9600)
                              ┌────────────────────▼────────────────────┐
                              │               HAL Unificado             │
                              │                (aros_hal.h)             │
                              └──────────┬───────────────────┬──────────┘
                                         │                   │
                     ┌───────────────────▼───────┐   ┌───────▼───────────────────┐
                     │     POSIX Linux Engine    │   │     Win32 Windows Engine  │
                     │  (process, socket, sync)  │   │  (process, socket, sync)  │
                     └───────────────────────────┘   └───────────────────────────┘
```

### Inviolable Architectural Principles:
1. **Zero Runtime Disk Lookups**: Decoupling between packaging (`.arapp`) and execution through isolated staging and in-RAM cache.
2. **Hardware Abstraction Layer (HAL)**: No direct operating system call (`fork`, `execvp`, `CreateProcessW`, `pthread_create`, `socket`) outside the scope of `src/platform/hal/`. Every invocation passes through `aros_hal.h`.
3. **Zero-Trust Secure Communication**: All IPC and control socket descriptors enforce mandatory symmetric timeouts (`SO_RCVTIMEO` and `SO_SNDTIMEO`), atomic `FD_CLOEXEC` closure and strict validation of binary frames.
4. **Safe Memory Allocation (Zero-Leak Discipline)**: Strict prohibition of direct reallocation (`ptr = realloc(ptr, ...)`). Every dynamic allocation requires a temporary intermediate pointer and deep release in the event of kernel memory failure.
5. **Elimination of Unsafe Primitives**: Absolute prohibition of `sprintf`, `strcpy`, `strcat`, `gets` or `scanf`. Only bounded primitives (`snprintf`) or direct calls with an argument vector (`execvp`) are accepted.

---

## 2. Hardware Abstraction Layer (ARKernel HAL)

ARKernel fully abstracts the ABI and system call differences between POSIX (Linux) and Windows NT (Win32) platforms, exposing a consistent C11 API.

```
src/platform/kernel/
├── include/
│   ├── ar_ipc.h              # Protocolo de quadros e transporte IPC
│   ├── ar_kernel.h           # Estruturas de controle de processos e subsistemas
│   └── ar_svc.h              # Service and daemon supervisor definitions
├── os/
│   ├── include/
│   │   └── aros_hal.h        # Unified public HAL declarations
│   ├── linux/                # Native Linux implementation (POSIX, epoll/poll, pthreads)
│   │   ├── file.c, fs.c, memory.c, module.c, poll.c, process.c, socket.c, ssl.c, thread.c, time.c
│   └── windows/              # Native Windows implementation (Win32, IOCP/select, Win32 threads)
│       ├── file.c, fs.c, memory.c, module.c, poll.c, process.c, socket.c, ssl.c, thread.c, time.c
└── svc/
    ├── svc_manager.c         # Service table management
    ├── svc_supervisor.c      # Supervision loop with exponential restart
    ├── svc_health.c          # Process liveness/healthcheck
    └── arkernel_main.c       # Ponto de entrada do kernel embarcado
```

### 2.1 HAL Subsystems
* **Processes (`ar_process_*`)**: Startup in an isolated process, non-blocking monitoring (`waitpid` with `WNOHANG`), graceful termination via signals (`SIGTERM` -> `SIGKILL`) and process group control (*Job Objects* on Windows and *Process Groups* on Linux).
* **Sockets & Networking (`ar_socket_*`)**: Non-blocking sockets (`O_NONBLOCK`), disabling of the Nagle buffer (`TCP_NODELAY`), immediate port reuse (`SO_REUSEADDR`) and immunity against DoS/Deadlock via strict configuration of `SO_RCVTIMEO` and `SO_SNDTIMEO`.
* **Synchronization & Threads (`ar_thread_*`, `ar_mutex_*`, `ar_cond_*`)**: Cross-platform mutual exclusion primitives and condition variables replacing busy-wait.
* **Dynamic Modules & SSL (`ar_module_*`, `ar_ssl_*`)**: Abstraction for loading dynamic libraries (`dlopen`/`LoadLibraryA`) and TLS channel via OpenSSL.

### 2.2 SPEC-01 Extensions — Zero-Copy, Concurrency, EventFD, MemFD and kTLS/ALPN

The `AROS_HAL_IO_ABI_VERSION` ABI (1) extends the unified HAL with high-performance I/O primitives, maintaining isolation: no consumer calls `socket`/`sendfile`/`memfd_create`/`setsockopt` directly.

| API | Description |
|---|---|
| `int ar_cpu_online_count(void)` | Number of online CPUs (sizes *shared-nothing* pools). |
| `int ar_socket_reuseport(int fd, int enable)` | Enables `SO_REUSEPORT` (one listener per worker). |
| `int ar_socket_set_nodelay(int fd, int enable)` | Turns `TCP_NODELAY` on/off (sub-ms latency). |
| `int ar_socket_set_cork(int fd, int enable)` | Write coalescing via `TCP_CORK`. |
| `ssize_t ar_socket_writev(int fd, const ar_iovec_t *iov, int iovcnt)` | Vectorized write (`writev`) over `ar_iovec_t`. |
| `ssize_t ar_socket_sendfile(int out_fd, int in_fd, uint64_t *offset, size_t count)` | Zero-copy sending of a file/memfd to a socket. |
| `int ar_eventfd_create(void)` / `ar_eventfd_notify(int)` / `ar_eventfd_drain(int)` | Worker notification to wake `ArPoll` without busy-wait. |
| `int ar_memfd_create_sealed(const char *name, const void *data, size_t len)` | Creates an immutable sealed memfd (`F_SEAL_*`) already populated with the data. |
| `int ar_memfd_verify_immutable(int fd, uint64_t *out_size)` | Verifies the immutability seals and returns the size. |
| `int ar_ssl_ctx_enable_ktls(void *ctx)` | Enables kTLS on the `SSL_CTX`. |
| `int ar_ssl_ctx_set_alpn_server(void *ctx, const uint8_t *protos, size_t protos_len)` | Configures the server ALPN list (e.g.: `h2`, `http/1.1`). |
| `void ar_ssl_get_alpn_selected(void *ssl, const uint8_t **out_proto, size_t *out_len)` | Retrieves the negotiated ALPN protocol. |
| `int ar_ssl_ktls_send_active(void *ssl)` | Indicates whether kTLS sending is active. |
| `ssize_t ar_ssl_sendfile(void *ssl, int in_fd, uint64_t offset, size_t count)` | Zero-copy `SSL_sendfile` (with safe fallback). |
| `int ar_socket_get_peer_ip(int fd, char *out_ip, size_t cap)` | Resolves the peer IP (IPv4/IPv6) without raw `getpeername`. |
| `ssize_t ar_fd_pread(int fd, void *buf, size_t count, uint64_t offset)` | Positioned read (`pread`) without moving the fd offset. |

The type `ar_iovec_t { const void *iov_base; size_t iov_len; }` is the canonical representation of I/O vectors in the HAL.

---

## 3. Inter-Process Communication Bus (IPC)

The ALRIOS IPC bus orchestrates all communication between the supervisor daemon (`arcore`), the command-line tools (`alrios`, `arpm`) and the native services.

### 3.1 Binary Framing Protocol (5-Byte Framing)
Every IPC frame transmitted by the bus strictly obeys the canonical binary header:

```
 0                   1                   2                   3
 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1 2 3 4 5 6 7 8 9 0 1
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|                      Payload Length (BE)                      |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
|  Frame Type   |             Payload Data (...)                |
+-+-+-+-+-+-+-+-+                                               |
|                             ...                               |
+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+-+
```

* **Bytes 0–3:** Total payload size in *Big-Endian* (`uint32_t`).
* **Byte 4:** Command type / Opcode (`uint8_t`):
  * `0x01` (`IPC_PING` / `IPC_CTL_PING`): Liveness pulse check.
  * `0x02` (`IPC_PONG`): Liveness pulse response.
  * `0x03` (`IPC_RESPONSE`): Operational command response.
  * `0x04` (`IPC_ERROR`): Structured error response.
  * `0x10` (`IPC_CTL_START`): Service boot request.
  * `0x11` (`IPC_CTL_STOP`): Service stop request.
  * `0x12` (`IPC_CTL_RELOAD`): Hot reload without state loss.
  * `0x13` (`IPC_CTL_STATUS`): Telemetry and process table.
  * `0x14` (`IPC_CTL_LIST`): Inventory of installed packages.
  * `0x15` (`IPC_CTL_POWER_OFF`): Graceful shutdown of the supervisor.
* **Bytes 5 onward:** Structured payload (C serial data or safe JSON).

### 3.2 SPEC-02 — Zero-Copy IPC (memfd) and AF_UNIX Upstreams

SPEC-02 adds two registration opcodes to the bus, allowing a service to deliver static content already sealed in the kernel (`memfd`) or to register an `AF_UNIX` upstream, without copying the body through the traditional path.

| Constant / API | Value | Description |
|---|---|---|
| `IPC_REGISTER_MEMFD` | `0x28` | Registers an app whose body is a sealed `memfd` (descriptor passed via `SCM_RIGHTS`). |
| `IPC_REGISTER_UNIX` | `0x29` | Registers an `AF_UNIX` upstream for streaming proxy. |
| `AR_IPC_MEMFD_ABI_VERSION` | `1` | ABI version of the `memfd` structures. |
| `AR_IPC_MEMFD_MAX_SLICES` | `128` | Maximum number of slices per manifest. |
| `AR_MEMFD_CACHE_NO_STORE` | `0` | Does not cache. |
| `AR_MEMFD_CACHE_NO_CACHE` | `1` | Sends a precomputed `ETag` and responds `304 Not Modified`. |
| `AR_MEMFD_CACHE_IMMUTABLE` | `2` | `public, max-age=31536000, immutable`. |

Packed structures (`#pragma pack(1)`, with an ABI `_Static_assert`):

| Structure | Size | Main fields |
|---|---|---|
| `ar_ipc_memfd_slice_t` | `216` B | `route_path[128]`, `content_type[64]`, `offset`, `size`, `crc32`, `cache_policy`, `is_notfound_fallback`. |
| `ar_ipc_memfd_manifest_t` | `27912` B | `app_name`, `route_host`, `route_mode`, `rate_limit`, `total_memfd_size`, `slice_count`, `slices[128]`. |
| `ar_ipc_unix_upstream_reg_t` | `516` B | `app_name`, `route_prefix`, `route_host`, `route_mode`, `methods`, `unix_sock_path[108]`, `rate_limit`. |

`int ar_ipc_unix_accept_authenticated(int listen_fd, int *out_fd, uint32_t *out_peer_pid)` accepts authenticated `AF_UNIX` connections (`SO_PEERCRED`), returning the descriptor and the peer PID.

---

## 4. Service Supervisor & Fault Tolerance

The supervisor daemon (`arcore`) monitors the integrity of all running daemons.

### 4.1 Finite State Machine (FSM)
Each supervised service transitions through the following deterministic states:
```
  [ UNREGISTERED ] ──── Carregar Manifesto ────▶ [ STOPPED ]
                                                    │
                                             power on / start
                                                    │
                                                    ▼
  [ RECOVERING ] ◀──── Falha do Processo ──── [ RUNNING ]
        │
   Backoff Exponencial
        │
        ▼
   (Automatic Restart)
```

### 4.2 Health Checking and Discard Policy
1. **Polling Cycle:** Every 500ms, the `svc_health` subsystem verifies the liveness of active processes via `waitpid(WNOHANG)`.
2. **Recovery Backoff:** Daemons that suffer an abrupt failure are automatically restarted with escalating delay (500ms, 1000ms, 2000ms, up to the tolerance limit).
3. **Mutex Deadlock Prevention:** All concurrent access strictly follows the global locking hierarchy:
   * Level 1: `g_supervisor_lock` (Global lifecycle scope)
   * Level 2: `g_service_table_lock` (Service state table)
   * Level 3: `g_ipc_client_lock` (Transmission over IPC sockets)

---

## 5. `.arapp` Packaging Subsystem & Tools

The ALRIOS ecosystem uses sealed `.arapp` packages generated by the `armake` tool.

### 5.1 `.arapp` Format Specification
* **Magic Header:** The first 16 bytes of the file contain the signature `ALRIGROUP@APP` followed by the binary version `0x0001` (little-endian).
* **File Body:** ZIP-compatible structured archive (pure `STORED` storage or deflated) containing the application manifest and all binaries and static resources.
* **Manifest (`*.arappmake`):** Must contain the magic bytes header `ALRIGROUP@APPMAKE` followed by the JSON declaration:
  ```json
  {
    "app": "arws",
    "version": "1.0.0",
    "name": "ALRI Web Server Gateway",
    "executable": "bin/arws",
    "autostart": true,
    "restart_on_crash": true,
    "env": {
      "PORT": "8080"
    }
  }
  ```

### 5.2 Official Tools
* **`alrios`**: Unified command interface for kernel governance (`power on`, `power off`, `status`, `start`, `stop`, `list`).
* **`arpm`**: Sovereign package manager for download, SHA-256 hash validation and secure extraction into staging without shell invocation.
* **`armake`**: Packaging utility, container extraction and generation of differential file snapshots.

---

## 6. Quality Gates and Code Governance

All builds and contributions to ALRIOS must be audited under corporate zero-tolerance criteria:
1. **Strict C11 Compilation:** Zero warnings under the flags `-std=c11 -Wall -Wextra -Wpedantic -Werror -Wstrict-prototypes -D_POSIX_C_SOURCE=200809L`.
2. **Regulatory Intellectual Property:** Mandatory copyright header in all files:
   ```c
   /*
    * Copyright (c) 2026 ALRIGROUP and its affiliates.
    * Engineered and maintained by ALRI Development.
    *
    * This code is licensed under the ARGLP - ALRI GROUP LICENSE PERMISSIVE
    * found in the LICENSE file in the root directory of this source tree
    * and at: https://github.com/alrigroup/licenses
    */
   ```
3. **Absolute Memory Safety:** Rigorous validation under Valgrind Memcheck / ASan with zero leaked bytes.
