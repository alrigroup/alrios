# AGENTS.md — ALRIOS Core Operating Protocol & Technical Invariants

> **Target Audience**: Autonomous AI Agents (Antigravity, Claude Code, Cursor, Copilot) & Systems Engineers.
> **Repository**: `alrios` (Sovereign OS runtime kernel, HAL, supervisor & developer tools)
> **Asset Owner**: ALRI Group | **Engineering**: ALRI Development
> **License**: ARGLP (ALRI Group License Permissive)
> **Primary Technical Reference**: [`DOCS.md`](DOCS.md) — canonical architecture & API manual.

---

## 1. Project Mission & Identity

ALRIOS is a user-space sovereign operating system kernel, Hardware Abstraction Layer (HAL) and microservice orchestrator written in strict ISO C11. It provides isolation, lifecycle and resilient supervision for the ALRI infrastructure (`arws`, `ardb`, `arcdn`, `arwe`, `arauth`).

Core binaries:
- **`arcore`** — runtime kernel & microservices supervisor.
- **`alrios`** — unified management CLI / daemon orchestrator.
- **`arpm`** — sovereign package manager.
- **`armake`** — sovereign application bundler (`.arapp`).

---

## 2. Directory Structure

```
alrios/
├── CMakeLists.txt
├── build_linux.sh / build.bat
├── include/alrios/platform/
│   ├── aros_hal.h            # Unified HAL public API (incl. SPEC-01)
│   └── ar_ipc.h              # IPC framing + SPEC-02 memfd/AF_UNIX structs
├── src/
│   ├── platform/hal/linux/   # Native Linux HAL (file, fs, memory, poll, socket, ssl, thread, time)
│   ├── platform/hal/windows/ # Native Windows HAL
│   ├── platform/kernel/      # Kernel, IPC, service supervisor
│   └── libraries/            # archive, crypto, manifest, vault, sdk, deploy
├── tests/                    # CTest suite (issue6..issue17, sdd_hal_io)
└── docs/                     # Developer, production, kernel, tools references
```

---

## 3. Build & Test Invariants

### 3.1 Strict toolchain
All native code compiles as strict C11 with warnings as errors:

```
-std=c11 -Wall -Wextra -Wpedantic -Werror -Wstrict-prototypes
-D_POSIX_C_SOURCE=200809L -D_GNU_SOURCE
```

### 3.2 Canonical build (Linux)
```bash
cmake -S . -B build-linux -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build-linux -j"$(nproc)"
ctest --test-dir build-linux --output-on-failure
```

- The `build-linux/` directory is a local, git-ignored artifact. If it ever references a legacy source path (e.g. `ALRIOS Ecosystem/alrios`), delete `build-linux/CMakeCache.txt` and `build-linux/CMakeFiles/` and reconfigure — do **not** commit build output.
- Test targets compile with `-UNDEBUG` (`tests/CMakeLists.txt`) so `assert()`-based checks actually run in Release builds.

---

## 4. Architectural Rules & The "NEVER" List

- ❌ **NEVER call the OS directly outside `src/platform/hal/`**: no raw `fork`, `execvp`, `socket`, `memfd_create`, `setsockopt`, `sendfile`, `pread` in consumers. Route everything through `aros_hal.h`.
- ❌ **NEVER bypass `ArPoll` with `select()`/`poll()` in services**: use `ar_poll_*` so workers stay portable (epoll on Linux, IOCP/select on Windows).
- ❌ **NEVER parse numeric input with `atoi()`**: use `strtol`/`strtoul` with explicit end-pointer and bounds validation.
- ❌ **NEVER pass unsealed memory across IPC**: memfd slices must be created with `ar_memfd_create_sealed()` and verified with `ar_memfd_verify_immutable()`.
- ❌ **NEVER send plaintext on a kTLS channel without checking `ar_ssl_ktls_send_active()`**; fall back to `ar_ssl_write` when kTLS is not active.
- ❌ **NEVER accept an `AF_UNIX` upstream without peer authentication**: use `ar_ipc_unix_accept_authenticated()` (`SO_PEERCRED`).
- ❌ **NEVER use `strcpy`/`strcat`/`sprintf`** in new code; use bounded `snprintf`/`memcpy` with explicit length checks.

---

## 5. SPEC-01 — HAL I/O Extensions

ABI: `AROS_HAL_IO_ABI_VERSION` (1). Canonical I/O vector:

```c
typedef struct ar_iovec {
    const void *iov_base;
    size_t      iov_len;
} ar_iovec_t;
```

| API | Description |
|---|---|
| `int ar_cpu_online_count(void)` | Online CPU count (sizes shared-nothing pools). |
| `int ar_socket_reuseport(int fd, int enable)` | `SO_REUSEPORT` toggle. |
| `int ar_socket_set_nodelay(int fd, int enable)` | `TCP_NODELAY` toggle. |
| `int ar_socket_set_cork(int fd, int enable)` | `TCP_CORK` toggle. |
| `ssize_t ar_socket_writev(int fd, const ar_iovec_t *iov, int iovcnt)` | Vectorized write. |
| `ssize_t ar_socket_sendfile(int out_fd, int in_fd, uint64_t *offset, size_t count)` | Zero-copy file/memfd send. |
| `int ar_eventfd_create(void)` / `ar_eventfd_notify(int)` / `ar_eventfd_drain(int)` | Wake an `ArPoll` loop without busy-wait. |
| `int ar_memfd_create_sealed(const char *name, const void *data, size_t len)` | Create a sealed immutable memfd. |
| `int ar_memfd_verify_immutable(int fd, uint64_t *out_size)` | Verify seals and report size. |
| `int ar_ssl_ctx_enable_ktls(void *ctx)` | Enable kTLS on an `SSL_CTX`. |
| `int ar_ssl_ctx_set_alpn_server(void *ctx, const uint8_t *protos, size_t protos_len)` | Server ALPN list (e.g. `h2`, `http/1.1`). |
| `void ar_ssl_get_alpn_selected(void *ssl, const uint8_t **out_proto, size_t *out_len)` | Negotiated ALPN protocol. |
| `int ar_ssl_ktls_send_active(void *ssl)` | Whether kTLS TX is active. |
| `ssize_t ar_ssl_sendfile(void *ssl, int in_fd, uint64_t offset, size_t count)` | `SSL_sendfile` zero-copy. |
| `int ar_socket_get_peer_ip(int fd, char *out_ip, size_t cap)` | Peer IP (IPv4/IPv6) through the HAL. |
| `ssize_t ar_fd_pread(int fd, void *buf, size_t count, uint64_t offset)` | Positioned read. |

---

## 6. SPEC-02 — IPC Zero-Copy (memfd) & AF_UNIX Upstreams

| Constant / API | Value | Description |
|---|---|---|
| `IPC_REGISTER_MEMFD` | `0x28` | Register an app whose body is a sealed memfd (fd via `SCM_RIGHTS`). |
| `IPC_REGISTER_UNIX` | `0x29` | Register an `AF_UNIX` upstream for stream proxying. |
| `AR_IPC_MEMFD_ABI_VERSION` | `1` | memfd struct ABI version. |
| `AR_IPC_MEMFD_MAX_SLICES` | `128` | Max slices per manifest. |
| `AR_MEMFD_CACHE_NO_STORE` | `0` | Do not cache. |
| `AR_MEMFD_CACHE_NO_CACHE` | `1` | Precomputed `ETag` + `304 Not Modified`. |
| `AR_MEMFD_CACHE_IMMUTABLE` | `2` | `public, max-age=31536000, immutable`. |

Packed ABI structs (`#pragma pack(1)` with `_Static_assert` size checks):

| Struct | Size | Main fields |
|---|---|---|
| `ar_ipc_memfd_slice_t` | `216` B | `route_path[128]`, `content_type[64]`, `offset`, `size`, `crc32`, `cache_policy`, `is_notfound_fallback`. |
| `ar_ipc_memfd_manifest_t` | `27912` B | `app_name`, `route_host`, `route_mode`, `rate_limit`, `total_memfd_size`, `slice_count`, `slices[128]`. |
| `ar_ipc_unix_upstream_reg_t` | `516` B | `app_name`, `route_prefix`, `route_host`, `route_mode`, `methods`, `unix_sock_path[108]`, `rate_limit`. |

`int ar_ipc_unix_accept_authenticated(int listen_fd, int *out_fd, uint32_t *out_peer_pid)` accepts authenticated `AF_UNIX` peers (`SO_PEERCRED`).

---

## 7. Pre-Commit & Pull Request Checklist

1. Strict C11 build is clean (`-Werror`), including tests.
2. `ctest --test-dir build-linux --output-on-failure` passes 13/13.
3. HAL isolation preserved: no raw syscalls outside `src/platform/hal/`.
4. Sealed-memfd and AF_UNIX paths use the SPEC-02 helpers.
5. Commits follow Conventional Commits and carry the mandatory trailer:
   `Signed-off-by: ALRI Development <263267091+alexsanderalri@users.noreply.github.com>`
6. Never commit directly to `main`; open a PR.
