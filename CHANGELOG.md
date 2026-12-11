# Changelog

## [1.0.0] — 2026-10-15

### Sovereign General Availability Release (v1.0.0)

First official stable version (GA) of the ALRIOS ecosystem, achieving functional, architectural and strict security parity between **Linux** and **Windows**.

### Release Highlights

- **Functional and Confinement Parity (Linux & Windows)**:
  - **Linux**: cgroups v2, PID/Mount namespaces, Landlock and strict seccomp-BPF.
  - **Windows**: Windows Job Objects with `KILL_ON_JOB_CLOSE`, strict memory control (`ProcessMemoryLimit` / `JobMemoryLimit`), active process limits (`ActiveProcessLimit`), anti-traversal canonical path containment and process mitigation policies against unauthorized creation of child processes.
- **Canonical I/O and Filesystem Layer (`fs_compat.h`)**:
  - Native Win32 implementation and emulation of POSIX `*at` calls (`openat`, `fstatat`, `unlinkat`, `mkdirat`, atomic `linkat` via hardlink with safe fallback), `pread`, `pwrite` and `flock`.
- **Runtime Compilation and Static Linking**:
  - Windows binaries compiled with `-static -static-libgcc`, executing sovereignly without the need for external DLLs or pre-installed runtimes.
  - Linux binaries compiled with maximum rigor (`-std=c11 -Wall -Wextra -Wpedantic -Werror -Wstrict-prototypes`).
- **Modular C11 Architecture and Governance**:
  - Sovereign kernel, daemon supervisor, event broker daemon (`ar_eventd`), cryptographic auditing (`ar_auditd`), time sync (`ar_chronod`), crash reporter (`ar_cored`) and resource monitor (`ar_resourced`).
  - Post-quantum cryptographic support (FIPS 204 ML-DSA-65 and FIPS 203 ML-KEM-768) integrated with Ed25519 signatures (FIPS 186-5 / RFC 8032).
  - Automated security gate for forbidden APIs approved with zero violations across 141 files.
- **Unified Open Source Licensing**:
  - Source code, documentation and specifications unified under the permissive **ARGLP - ALRI GROUP LICENSE PERMISSIVE** license.

---

## [0.9.3] — 2026-10-15

### Linux-only release

- Main publication temporarily limited to the Linux x64 installer.
- Release pipeline simplified so as not to block the release while Windows portability is fixed and validated.
- Tests, unused development server, generated files, local caches and agent-only instructions removed from the checkout.

## [0.9.2] — 2026-10-15

### Public release candidate for v1.0

This version begins validation of real-world use before the v1.0 stabilization. The previous Git history is preserved for traceability, bisect, auditing and compatibility comparison.

### Highlights

- Modular C11 architecture for kernel, HAL, supervisor, CLI, packaging and SDK.
- PKI/notary chain, hybrid signatures and integrated post-quantum cryptographic support.
- Zero-disk execution, sandbox policies, vault, auditing, authenticated IPC and event bus.
- Hot reload, socket transfer, connection draining and contextual supervision.
- Reproducible builds, SBOM/provenance, strict `arcc` compiler and forbidden API gate.

### Qualification of the candidate revision

In the revision immediately preceding the version bump:

- Linux Release build approved with no observed warnings;
- 60/60 CTest tests approved in the expected network environment;
- 60/60 tests approved with ASan/UBSan, with no observed diagnostic;
- forbidden API gate approved across 221 files;
- six fuzzers executed with 100,000 cases limited per target, totaling 600,000 executions with no observed crash.

A run with a fully isolated network obtained 59/60 because `test_app_lifecycle` requires a timeout for a TEST-NET address; without a route, the stack may return an error immediately. The case passed repeatedly using the host's normal network.

### Known limitations

- This publication is temporarily exclusive to Linux x64.
- Windows remains out of this version, pending portability fixes and native validation.
- The automated suite is not equivalent to individually executing all 88 documented adversarial plans.
- This version does not claim an absolute absence of vulnerabilities.

[0.9.3]: https://github.com/alrigroup/alrios/compare/v0.9.2...v0.9.3
[0.9.2]: https://github.com/alrigroup/alrios/compare/v0.9.1...v0.9.2
