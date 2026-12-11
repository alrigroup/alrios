# Complete Linux -> Windows Portability Mapping (ALRIOS)

**Scope:** Architectural and static source-code audit at `/home/alexsanderalri/Documentos/ALRIGROUP/ALRIOS Ecosystem/alrios`.  
**Objective:** Map all components, system calls, build assumptions, workflows and pipelines that currently make ALRIOS Linux-only (*Linux-only*), defining the adaptations required for native and secure execution on Windows.

---

## 1. Executive Conclusion

The ALRIOS ecosystem has a partial foundation for Win32 in the HAL (`src/platform/hal/windows/`), but **it does not currently offer functional and secure Windows support equivalent to Linux**.

1. **Replacement by Null Stubs**: Critical system modules (IPC v2, Guest Channel, Sandboxing, Sovereign Loader, Atomic Swap and Socket Handover) are deliberately replaced on Windows by stubs that return an immediate error (`-1`, `_UNSUPPORTED` or `_PLATFORM`).
2. **MSVC Compilation Blockage**: Several libraries (`arsdk_app`, `arsensitive_mem`, `arvault_store`, `arindex`, `ardeploy`, daemons) unconditionally include and use POSIX headers and calls (`unistd.h`, `fcntl.h`, `poll.h`, `pthread.h`, `madvise`, `openat`, `O_NOFOLLOW`, `O_CLOEXEC`, `FICLONE`).
3. **Absence of Security Equivalents**: Seccomp and Landlock isolation, in-memory execution of signed executables via sealed `memfd_create` (`F_ADD_SEALS`) and PSI monitoring (`/proc/pressure/memory`) have no counterpart implemented on Windows.
4. **Installer and Distribution**: The Windows installer attempts to download `alrios-windows-x64-installer.zip`, but the official GitHub Actions workflow strictly builds and publishes `alrios-installer-linux-x64`.

---

## 2. Blocker Matrix and Direct Incompatibilities

### 2.1 POSIX Code in Global Targets (MSVC Build Blockers)

| Component | Files and Lines | POSIX / Linux-only Cause | Adaptation Required for Windows |
|---|---|---|---|
| **App SDK** (`arsdk_app`) | `src/libraries/sdk/app.c:21-30, 105-116, 526-647, 742` | Includes `unistd.h`, `fcntl.h`, `poll.h`, POSIX sockets; invokes `fcntl(F_GET_SEALS)`, `poll()`, `clock_gettime()`. | Separate application logic into a portable core and secret transport via `HANDLE` / authenticated Named Pipe instead of an `int` descriptor. |
| **Sensitive Memory** (`arsensitive_mem`) | `src/libraries/memory/sensitive.c:19-24, 33-44, 46-66, 73-96` | Uses `pthread_mutex_t`, `PTHREAD_MUTEX_INITIALIZER`, `unistd.h` and `madvise(MADV_DONTDUMP)`. | Migrate synchronization to the HAL or `SRWLOCK`; use `VirtualLock` to prevent swap and configure Crash Dumps via WER. |
| **Vault Store** (`arvault_store`) | `src/libraries/vault/store.c:19-32, 1081-1173, 1229-1241` | Depends on `memfd` for secrets; the Windows persistence path uses `fopen` without ACLs equivalent to `0600`. | Use `CreateFileMappingW` with a restrictive DACL or Named Pipe for IPC; apply explicit DACLs for user/service on storage. |
| **Index & Layering** (`arindex`, `ardeploy`) | `src/libraries/package/index.c:13-19, 436-446`<br>`src/libraries/package/index_writer.c:12-22, 302-322`<br>`src/libraries/deploy/layering.c:16-31, 138-174, 314-530` | Use of relative descriptors: `openat()`, `O_NOFOLLOW`, `O_CLOEXEC`, `fchmodat()`, `mkstemp()`, `dirent.h`, `ioctl(FICLONE)`. | Implement `HANDLE`-based filesystem operations via `CreateFileW(FILE_FLAG_OPEN_REPARSE_POINT)`, reparse point validation and ACLs. |
| **Audit and Daemons** | `src/libraries/audit/hash_chain.c:15-23, 323-355`<br>`src/daemons/ar_auditd/main.c:18-23`<br>`src/daemons/ar_chronod/main.c:16-23`<br>`src/daemons/ar_cored/main.c:20-25`<br>`src/daemons/ar_eventd/main.c:17-28` | Use of POSIX locks `fcntl()`, Unix descriptors, `AF_UNIX`, POSIX signals and `poll()`. | Port locking to `LockFileEx`, IPC to authenticated local Named Pipes and lifecycle to the Service Control Manager (SCM). |
| **Resource Daemon** (`ar_resourced`) | `src/daemons/ar_resourced/main.c:111-116`<br>`src/libraries/resources/psi.c:307-313` | Requires strict reading of `/proc/pressure/memory` (Linux PSI). Fails immediately outside Linux. | Abstract the memory pressure metric: on Windows, use `GlobalMemoryStatusEx`, `GetPerformanceInfo` and Job Object counters. |
| **SDK Merge** | `src/CMakeLists.txt:346-405` | The packaging script calls `ar -x`, `ar qc` and `ranlib`, incompatible with MSVC's `lib.exe`. | Use a specific branch for MSVC calling `lib.exe` or export static targets without destructive `.a` unification. |

---

## 3. Existing Null Stubs on Windows (Runtime-Critical)

When CMake is configured outside Linux, the following files are selected:

| Module | Windows Stub File | Impact on Operation |
|---|---|---|
| **IPC Channel v2** | `src/libraries/ipc/ipc_channel_unsupported.c` | All read/write operations return `-1`. Communication between components inoperative. |
| **IPC Multiplexer** | `src/libraries/ipc/epoll_multiplexer_unsupported.c` | Asynchronous event waiting not supported (depends on `epoll`). |
| **Memloader** | `src/libraries/loader/memloader_unsupported.c` | Does not execute code from sealed memory (`memfd`). |
| **Sovereign Loader** | `src/libraries/loader/sovereign_loader_unsupported.c` | Staging and integrity verification of `.arapp` fail with a platform error. |
| **Sandbox Mounts** | `src/libraries/sandbox/mounts_unsupported.c` | Directory isolation, private namespaces and chroot inoperative. |
| **Process Isolation** | *Target missing on Windows* | Seccomp, cgroups v2 and Linux namespaces do not exist on Windows. |
| **Devmode Jail** | `src/libraries/sandbox/devmode_jail_unsupported.c` | The controlled development environment fails to start. |
| **Descriptor Passing** | `src/libraries/deploy/fd_pass_unsupported.c` | Does not transfer open sockets between processes (no `SCM_RIGHTS`). |
| **Socket Handover** | `src/libraries/supervisor/socket_handover_unsupported.c` | Zero-downtime update fails to transfer the socket listener. |
| **Connection Drain** | `src/libraries/deploy/drain_unsupported.c` | Does not perform graceful draining of active connections. |
| **Version Atomic Swap** | `src/libraries/deploy/atomic_swap_unsupported.c` | There is no atomic activation of a new release via atomic symlink. |
| **Guest Channel & Router** | `src/libraries/ipc/guest_channel_unsupported.c`<br>`src/libraries/supervisor/guest_router_unsupported.c` | Host <-> guest message routing and supervisor control inoperative. |
| **Lifecycle Hooks** | `src/libraries/hooks/hooks_unsupported.c` | Post-install and pre-activation hooks disabled. |

---

## 4. Failure Audit in the Current Windows HAL (`src/platform/hal/windows/`)

Although Win32 code exists, we identified vulnerabilities and technical limitations:

1. **Indiscriminate Use of ANSI APIs and `MAX_PATH` Buffers**:
   - `file.c`, `fs.c`, `module.c`, `process.c`: use `CreateDirectoryA`, `CreateFileA`, `LoadLibraryA`, `CreateProcessA` and static buffers of 260 bytes.
   - *Risk:* Unicode path corruption (accents, international directories), buffer overflow and failures on long paths (> 260 characters).
   - *Fix:* Migrate entirely to Unicode APIs (`*W`), strict UTF-8 conversion via `MultiByteToWideChar`, and dynamic allocation.

2. **Socket Handle Truncation (`SOCKET` -> `int`)**:
   - `src/platform/hal/windows/socket.c`: Casts `SOCKET` (which is a 64-bit `UINT_PTR` on Windows x64) to a 32-bit `int` (`(int)s`, `(SOCKET)fd`).
   - *Risk:* Handle truncation, descriptor corruption, I/O on crossed connections and undefined behavior.
   - *Fix:* Create an abstract type `ar_socket_handle_t` preserving `uintptr_t` integrity.

3. **Multiplexing via `select()` with `FD_SETSIZE`**:
   - `src/platform/hal/windows/poll.c`: Emulates `poll` using `select()`.
   - *Risk:* Rigid maximum limit of 64 sockets per set (`FD_SETSIZE`), $O(N)$ complexity and lack of scalability.
   - *Fix:* Rewrite the asynchronous I/O backend to use I/O Completion Ports (IOCP).

4. **Signals and Forced Process Termination**:
   - `process.c`: Both `AR_PROCESS_SIGNAL_TERM` and `KILL` execute `TerminateProcess()`. There is no graceful termination protocol.
   - `HUP` is not supported, breaking the reload mechanism without restart.
   - Race window in the creation of processes associated with Job Objects (they must be created suspended with `CREATE_SUSPENDED`, bound to the Job Object and only then resumed).

5. **Thread Creation via `CreateThread`**:
   - `thread.c`: Uses `CreateThread` directly instead of `_beginthreadex`, which can cause resource leaks in the C/C++ CRT.

---

## 5. Scripts, Infrastructure and Installation

1. **Unsafe `.bat` Scripts**:
   - `stop.bat`: Runs `taskkill /f /im node.exe`, `python.exe` and indiscriminately terminates PIDs bound to local ports, potentially taking down the developer's third-party services.
   - `build.bat`: Forces inclusion of `C:\Program Files\Go\bin`, deletes `db.sqlite` and local data before compilation and does not check prerequisites such as OpenSSL.
2. **Unsafe Download in the Win32 Installer**:
   - `src/commands/arinstall/installer_core.c`: Uses `URLDownloadToFileA` without prior verification of the SHA-512 hash or the manifest's digital signature.
   - ZIP extraction (`extract_zip_to_dir`) does not validate individual return values and has no explicit defense against *Zip Slip* on relative paths.
3. **Absence of a Windows Service**:
   - The project has `alrios.service` (Systemd for Linux), but does not implement a Windows Service binary or registration in the Service Control Manager (SCM).

---

## 6. Sequential Roadmap for Windows Implementation

### Phase 0: Architecture and Platform Contracts
- [ ] Define formal support profiles: Developer CLI vs. Full Runtime vs. Windows Service.
- [ ] Create opaque types for handles in the HAL (`ar_file_t`, `ar_socket_t`, `ar_proc_t`), eliminating the use of `int` as a universal identifier.
- [ ] Specify the secret delivery and execution model on Windows (replacing the `memfd` semantics with authenticated on-disk staging under a restrictive DACL).

### Phase 1: Build Portability (MSVC)
- [ ] Split libraries with POSIX code (`arsdk_app`, `arsensitive_mem`, `arvault_store`, `arindex`, `ardeploy`) into a common core and `_linux.c` / `_windows.c` backends.
- [ ] Replace the static file concatenation script (`ar`) in CMake with native `lib.exe` compatibility.
- [ ] Create CMake presets (`windows-msvc-release`) configuring include paths and OpenSSL libraries via `vcpkg` or deterministic directories.

### Phase 2: Mature and Secure Windows HAL
- [ ] Migrate all file, directory, module and process functions in the HAL to Unicode (`W`) variants with normalized UTF-8 paths.
- [ ] Eliminate `SOCKET` to `int` casts.
- [ ] Create an IOCP backend to replace the emulation via `select()`.
- [ ] Implement atomic and secure creation of processes associated with Job Objects with a restricted token.

### Phase 3: IPC, Local Identity and Isolation
- [ ] Implement IPC transport over restricted local Named Pipes (`PIPE_REJECT_REMOTE_CLIENTS`) with caller SID/PID verification.
- [ ] Replace `SCM_RIGHTS` with controlled socket transfer via `WSADuplicateSocket` and handles via `DuplicateHandle`.
- [ ] Implement `arsandbox_windows` using AppContainer, restricted tokens, Job Objects and process mitigation policies.

### Phase 4: Deploy, Service and Installer
- [ ] Implement atomic version activation on Windows using pointer files with `ReplaceFileW`.
- [ ] Create a Windows service host integrated with the SCM.
- [ ] Update the `arinstall` installer to validate cryptographic signatures of downloaded packages and extract files with ACL protection.
- [ ] Fix the `.bat` scripts to operate exclusively on the ALRIOS instance processes via Job Objects.

### Phase 5: CI/CD and Validation
- [ ] Configure a mandatory `windows-latest` runner in GitHub Actions.
- [ ] Enable MSVC compilation with `/W4 /WX`.
- [ ] Run automated tests in a clean Windows environment before generating any public release.
