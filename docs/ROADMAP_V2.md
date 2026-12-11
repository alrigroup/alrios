# ALRIOS Ecosystem — Architectural Evolution and Official Roadmap (v1.1+)
**Strategic Engineering Document and Future Specifications**  
*ALRIGROUP & ALRI Development*

---

## 1. ARAUTH v2 — Security Profile Matrix & Execution Models
*(From Basic Login to Governmental / Military Grade with Post-Quantum Cryptography)*

`arauth` does not impose a single rigid model. It implements **4 Security Execution Tiers**, allowing anything from ultra-light, frictionless logins to maximum paranoia mode:

```
┌─────────────────────────────────────────────────────────────────────────────┐
│                       ARAUTH SECURITY PROFILES MATRIX                       │
├───────────────────┬───────────────────┬───────────────────┬─────────────────┤
│    TIER 0: LITE   │ TIER 1: STANDARD  │ TIER 2: ENTERPRISE│ TIER 3: PARANOID│
│   (Dev / Local)   │  (SaaS / Web App) │(Bancos / Fintechs)│(Gov / Defesa)   │
├───────────────────┼───────────────────┼───────────────────┼─────────────────┤
│ • User + Senha    │ • Senha + TOTP    │ • 2FA/3FA Obrigat.│ • 3FA + PQC     │
│ • SFA Simples     │ • Magic Links     │ • WebAuthn/Passkey│ • FIPS 204      │
│ • PBKDF2 / SHA-2  │ • Argon2id        │ • Device Binding  │   (ML-DSA-65)   │
│ • Classic JWT     │ • Ed25519 Token   │ • RTR + mTLS      │ • FIPS 203      │
│ • Long session    │ • 15 min TTL + RTR│ • Risk Analysis   │   (ML-KEM-768)  │
│                   │                   │   (Adaptive Auth) │ • Hardware Key  │
│                   │                   │                   │ • Zero Trust IPC│
└───────────────────┴───────────────────┴───────────────────┴─────────────────┘
```

### 1.1 Supported Authentication Factors:
- **Something you know (Knowledge)**: High-entropy passwords, PIN, Passphrases.
- **Something you have (Possession)**: Hardware Keys (YubiKey / FIDO2), TOTP (Aegis/Google Auth), PIV Smartcard, disposable SMS/Email.
- **Something you are (Inherence)**: Native WebAuthn biometrics (TouchID, FaceID, Windows Hello biometric reader).
- **Contextual Factors (Adaptive/Risk-Based)**: Continuous validation of IP, ASN, geolocation and device fingerprint.

### 1.2 The 4 Tiers in Detail:

1. **TIER 0: LITE (Single-Factor - SFA)**:
   - Use: Local internal apps, dev tools, prototypes and software without sensitive data.
   - Mechanics: Email/User + Password with fast PBKDF2/SHA-512. No mandatory 2FA.
2. **TIER 1: STANDARD (Optional 2FA / SaaS — e.g.: ArgonGE)**:
   - Use: Schools, commercial web platforms, management dashboards.
   - Mechanics: Argon2id for passwords + support for TOTP and Magic Links. Tokens signed with **Ed25519**. Short Access Token (15m) + Refresh Token Rotation (RTR) in an `HttpOnly` cookie.
3. **TIER 2: ENTERPRISE (Fintech / Banking / Compliance)**:
   - Use: Banks, payment gateways, medical records (LGPD/HIPAA).
   - Mechanics: **Mandatory Passkeys / WebAuthn** (phishing-immune). mTLS communication between microservices. Risk-based Adaptive Authentication with **Step-Up Authentication** (requires biometrics/physical key on high-value routes, such as transfers or bulk deletions).
4. **TIER 3: PARANOID / SOVEREIGN (Government, Defense and Critical Infrastructure)**:
   - Use: Military, central bank, governmental systems or the kernel's `SOVEREIGN-MAX` profile.
   - Mechanics: **Mandatory 3FA** (Password + Hardware Token + Biometrics).
   - **Native Post-Quantum Cryptography (PQC)**:
     - Token and session signatures with **FIPS 204 ML-DSA-65**.
     - Key encapsulation and transit with **FIPS 203 ML-KEM-768**.
     - Immutable hash-chain trail in the `ar_auditd` daemon.

---

## 2. The Universal Permission Hierarchy (Tenant ➔ Group ➔ Role ➔ Access)
*(Inspired by the vRP/FiveM Groups and Permissions model and AWS IAM)*

The backend of the applications **does not query the database directly** to check access; it asks declarative questions to `arauth`:

```
[ TENANT / COMPANY ] (ex: "alrigroup", "objective-school")
        │
        ├──▶ [ GROUPS ] (ex: "master", "staff", "teachers", "finance")
        │         │
        │         └── Roles: "ceo", "developer", "coordinator"
        │                   │
        │                   └── Permissions/Flags: ["exams.create", "exams.read", "*"]
        │
        └──▶ [ INDIVIDUAL USER ]
                  ├── Belongs to Groups: ["teachers"]
                  ├── Automatically inherits all group accesses
                  │
                  └── Individual Exceptions (Overrides):
                        ├── + Extra Permission: "system.debug" (this user only)
                        └── - Explicit Denial: "!exams.delete" (surgical block)
```

### 2.1 App Declarative API:
```javascript
// The app does not know how the permission was computed; it only asks:
if (!await arauth.hasPermission(userId, "exams.delete", { tenant: "escola-xyz" })) {
    return res.status(403).json({ error: "Access denied: 'exams.delete' required" });
}
```
- **Fast In-Memory Check (O(1))**: Permissions are compiled at login and validated in microseconds in RAM.
- **Wildcard Support (`*`)**: Absolute power for master groups.

---

## 3. The 3 ARAUTH Operation Modes

1. **Standalone / Embedded Mode (Offline / Client Apps)**:
   - Any app built by ALRIGROUP for external clients imports `arauth` as its own engine.
   - **Link to ALRIGROUP: ZERO.** Fully offline and on-premises, with no telemetry. User data and permissions stay in the client's local database (`storage/<app>/auth.db`).
2. **Self-Hosted IdP Mode (Client's Corporate SSO)**:
   - Companies running ALRIOS can host their own private SSO portal (e.g.: `auth.cliente.com`).
3. **Official Federated Mode (`alriauth.web` at `auth.alrigroup.com`)**:
   - Official ALRIGROUP accounts service for the cloud.

---

## 4. ALRIAUTH.WEB — The Official Identity Portal (auth.alrigroup.com)
*(Evolution of the former remodeled arapiauth)*

- **Role**: It is the visual shell and public portal of ALRIGROUP (equivalent to `account.google.com`).
- **IT HAS NO BUSINESS LOGIC OF ITS OWN (Pass-Through / Gateway / BFF)**:
  - It does not perform manual hashing nor invent database rules; it only receives HTTP requests from the frontend and invokes the `arauth` engine.
- **Liquid Glass Frontend (ARWE)**:
  - Modern screens for login, quick signup, password recovery, MFA/Passkeys and SSO consent (*"Sign in with ALRIGROUP"*).
- **Lean APIs (6 fundamental routes)**:
  - `POST /api/v1/auth/login`
  - `POST /api/v1/auth/register`
  - `GET  /api/v1/auth/me`
  - `POST /api/v1/auth/logout`
  - `GET  /oauth/authorize` & `POST /oauth/token` (SSO Flow)
  - `GET  /.well-known/jwks.json` (Public key for offline token validation)

---

## 5. ARAPIAUTH v2 — High-Performance Static Middleware

- Route interceptor for APIs in the applications.
- **Local Validation in RAM (Zero Network Calls)**:
  - Validates the Ed25519 asymmetric signature of the Bearer Token in `< 0.05ms` in memory using the public key.
- **Dual Support**: User tokens and M2M microservice keys (`alri_live_xxxxxxxx`).

---

## 6. ARDB v2 — Universal Multi-Model Storage Engine

### 6.1 "One Engine, Multiple Protocols"
A single C binary compiled on the node, consuming less than 30MB of RAM and exposing the market's standard protocols:
1. **PostgreSQL Wire Protocol (Port 5432)**: Compatible with DBeaver, TypeORM, Prisma, etc.
2. **MySQL Wire Protocol (Port 3306)**: Compatible with MySQL drivers and ecosystems.
3. **Redis RESP Protocol (Port 6379)**: Ultra-fast lock-free cache (Lock-free Atomic CAS), TTL, queues and Pub/Sub.
4. **Graph Engine (IPC / GraphQL / Cypher)**: Native vertices and edges on disk, without expensive JOINs.

### 6.2 Multi-Tenancy and Concurrency:
- Automatic storage isolation: `storage/<app>/data.db`.
- WAL2 mode without concurrent stalls and hot atomic backups with AES-256-GCM.

---

## 8. AR_LOGD & Sovereign Mandatory Logging Subsystem (Kernel/Supervisor)

### 8.1 Motivation and Host Decoupling
ALRIOS must not depend on Linux's `systemd-journald` or Windows' Event Viewer for the observability of its processes. The supervisor (`arcore`) must have a native subsystem for managing, rotating and isolating logs.

### 8.2 Standardized Directory Structure
Every application executed under the ALRIOS ecosystem will have its output streams mandatorily redirected to:
```
/opt/alrios/arcore/logs/
├── system/
│   ├── arcore.log
│   └── arws_access.log
└── apps/
    └── <app_id>/
        ├── stdout.log         # Standard output captured via a non-blocking pipe
        ├── stderr.log         # Erros capturados via pipe
        ├── lifecycle.log      # Spawn, PID, restarts, OOM e exit codes
        └── audit.log          # SHA-256 cryptographic hash chain (forensic)
```

### 8.3 Mandatory Capture and I/O Protection
- **Redirection at Spawn (`ar_process_spawn`)**: Child processes do not inherit the terminal; descriptors `1` (stdout) and `2` (stderr) are bound to pipes managed by the supervisor.
- **Asynchronous Ring Buffer in RAM**: Non-blocking reading via `epoll`/`kqueue` in a dedicated worker to guarantee that an application printing at high frequency never freezes the `arcore` main loop.
- **Disk Exhaustion Prevention (Disk DoS)**:
  - Automatic rotation upon reaching 10 MB per file (`.1.log.gz`).
  - Default maximum quota of 50 MB per application with defensive rate-limiting (`[LOG_RATE_LIMITED]`).

### 8.4 Unified CLI Interface
- `alrios logs <app_id>` (Last lines)
- `alrios logs <app_id> -f` (Real-time follow)
- `alrios logs <app_id> --stderr` (Errors-only filter)
- `alrios logs <app_id> --audit` (Hash chain integrity verification)

---

## 9. Active Backlog & Topics Under Analysis
- **Optional Encryption of `.arapp` Packages**: Specification in progress on intellectual property protection, machine sealing (TPM/KEM) and direct loading into volatile memory (sealed `memfd_create`).
