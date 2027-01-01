#![forbid(unsafe_code)]

//! Pure, memory-safe security validation and cryptographic verification primitives.

use std::fs::File;
use std::hint::black_box;
use std::io::{self, Read};
use std::path::Path;

/// Maximum length (excluding NUL) for an ALRIOS application name (`AR_APP_NAME_MAX - 1`).
pub const MAX_APP_NAME_LEN: usize = 63;

/// Maximum length (excluding NUL) for a manifest relative path (`AR_ENTRY_MAX - 1`).
pub const MAX_REL_PATH_LEN: usize = 255;

/// Maximum length (excluding NUL) for a Vault secret key (`AR_SECRET_KEY_MAX - 1`).
pub const MAX_SECRET_NAME_LEN: usize = 63;

/// Maximum length (excluding NUL) for a Landlock root path.
pub const MAX_LANDLOCK_PATH_LEN: usize = 1023;

/// Error returned by `alrios-sec` core operations.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SecError {
    /// Input violates syntactic or security validation rules.
    Invalid,
    /// Underlying filesystem I/O failure.
    Io,
    /// Cryptographic digest mismatch.
    Mismatch,
    /// Output buffer is too small.
    BufferTooSmall,
}

/// Constant-time byte slice equality comparison.
///
/// Always scans all bytes when lengths match, using `black_box` to prevent
/// compiler short-circuiting.
#[must_use]
pub fn ct_eq(a: &[u8], b: &[u8]) -> bool {
    if a.len() != b.len() {
        return false;
    }
    let mut diff: u8 = 0;
    for (&x, &y) in a.iter().zip(b.iter()) {
        diff |= black_box(x ^ y);
    }
    black_box(diff) == 0
}

fn is_ascii_control(b: u8) -> bool {
    b < 0x20 || b == 0x7f
}

fn is_ident_char(b: u8) -> bool {
    b.is_ascii_alphanumeric() || matches!(b, b'.' | b'_' | b'-')
}

/// Validate an ALRIOS application name.
///
/// Rules:
/// - Non-empty and at most `MAX_APP_NAME_LEN` (63) bytes.
/// - Only ASCII `[A-Za-z0-9._-]`.
/// - Must not start with `.` or `-` (prevents `.` / `..` traversal and CLI option injection).
/// - Must not contain `..` anywhere.
pub fn validate_app_name(name: &str) -> Result<(), SecError> {
    let bytes = name.as_bytes();
    if bytes.is_empty() || bytes.len() > MAX_APP_NAME_LEN {
        return Err(SecError::Invalid);
    }
    if bytes[0] == b'.' || bytes[0] == b'-' {
        return Err(SecError::Invalid);
    }
    if !bytes.iter().all(|&b| is_ident_char(b)) {
        return Err(SecError::Invalid);
    }
    if name.contains("..") {
        return Err(SecError::Invalid);
    }
    Ok(())
}

/// Validate a manifest relative path (e.g. `entry` or packaged file path).
///
/// Rules:
/// - Non-empty and at most `MAX_REL_PATH_LEN` (255) bytes.
/// - No leading `/` or `\` (blocks absolute paths).
/// - No backslashes `\` or ASCII control characters (`< 0x20` or `0x7F`), including NUL.
/// - No Windows drive prefixes (`C:...`).
/// - No empty segments (`//`, trailing `/`), no `.` or `..` segments.
pub fn validate_rel_path(path: &str) -> Result<(), SecError> {
    let bytes = path.as_bytes();
    if bytes.is_empty() || bytes.len() > MAX_REL_PATH_LEN {
        return Err(SecError::Invalid);
    }
    if bytes[0] == b'/' || bytes[0] == b'\\' {
        return Err(SecError::Invalid);
    }
    if bytes.len() >= 2 && bytes[0].is_ascii_alphabetic() && bytes[1] == b':' {
        return Err(SecError::Invalid);
    }
    if bytes.iter().any(|&b| b == b'\\' || is_ascii_control(b)) {
        return Err(SecError::Invalid);
    }
    for segment in path.split('/') {
        if segment.is_empty() || segment == "." || segment == ".." {
            return Err(SecError::Invalid);
        }
    }
    Ok(())
}

/// Validate a Vault secret key / filename.
///
/// Strict `^[A-Za-z0-9._-]+$`, length `1..=63`, and never `.` or `..`.
pub fn validate_secret_name(name: &str) -> Result<(), SecError> {
    let bytes = name.as_bytes();
    if bytes.is_empty() || bytes.len() > MAX_SECRET_NAME_LEN {
        return Err(SecError::Invalid);
    }
    if name == "." || name == ".." || name.contains("..") {
        return Err(SecError::Invalid);
    }
    if !bytes.iter().all(|&b| is_ident_char(b)) {
        return Err(SecError::Invalid);
    }
    Ok(())
}

/// Sanitize and normalize an absolute Linux Landlock root path.
///
/// Rules:
/// - Must start with `/` and be `<= MAX_LANDLOCK_PATH_LEN` bytes.
/// - Rejects backslashes, NUL, and ASCII control characters.
/// - Rejects any `.` or `..` path component.
/// - Collapses redundant `/` separators and strips trailing `/` (except for `"/"`).
pub fn sanitize_landlock_path(path: &str) -> Result<String, SecError> {
    let bytes = path.as_bytes();
    if bytes.is_empty() || bytes.len() > MAX_LANDLOCK_PATH_LEN {
        return Err(SecError::Invalid);
    }
    if bytes[0] != b'/' {
        return Err(SecError::Invalid);
    }
    if bytes.iter().any(|&b| b == b'\\' || is_ascii_control(b)) {
        return Err(SecError::Invalid);
    }

    let mut normalized = String::with_capacity(bytes.len());
    for segment in path.split('/') {
        if segment.is_empty() {
            continue;
        }
        if segment == "." || segment == ".." {
            return Err(SecError::Invalid);
        }
        normalized.push('/');
        normalized.push_str(segment);
    }

    if normalized.is_empty() {
        normalized.push('/');
    }
    Ok(normalized)
}

/// Pure-Rust FIPS 180-4 SHA-256 streaming hasher.
#[derive(Clone)]
pub struct Sha256 {
    state: [u32; 8],
    buf: [u8; 64],
    buf_len: usize,
    total_bits: u64,
}

const SHA256_IV: [u32; 8] = [
    0x6a09_e667,
    0xbb67_ae85,
    0x3c6e_f372,
    0xa54f_f53a,
    0x510e_527f,
    0x9b05_688c,
    0x1f83_d9ab,
    0x5be0_cd19,
];

const SHA256_K: [u32; 64] = [
    0x428a_2f98, 0x7137_4491, 0xb5c0_fbcf, 0xe9b5_dba5,
    0x3956_c25b, 0x59f1_11f1, 0x923f_82a4, 0xab1c_5ed5,
    0xd807_aa98, 0x1283_5b01, 0x2431_85be, 0x550c_7dc3,
    0x72be_5d74, 0x80de_b1fe, 0x9bdc_06a7, 0xc19b_f174,
    0xe49b_69c1, 0xefbe_4786, 0x0fc1_9dc6, 0x240c_a1cc,
    0x2de9_2c6f, 0x4a74_84aa, 0x5cb0_a9dc, 0x76f9_88da,
    0x983e_5152, 0xa831_c66d, 0xb003_27c8, 0xbf59_7fc7,
    0xc6e0_0bf3, 0xd5a7_9147, 0x06ca_6351, 0x1429_2967,
    0x27b7_0a85, 0x2e1b_2138, 0x4d2c_6dfc, 0x5338_0d13,
    0x650a_7354, 0x766a_0abb, 0x81c2_c92e, 0x9272_2c85,
    0xa2bf_e8a1, 0xa81a_664b, 0xc24b_8b70, 0xc76c_51a3,
    0xd192_e819, 0xd699_0624, 0xf40e_3585, 0x106a_a070,
    0x19a4_c116, 0x1e37_6c08, 0x2748_774c, 0x34b0_bcb5,
    0x391c_0cb3, 0x4ed8_aa4a, 0x5b9c_ca4f, 0x682e_6ff3,
    0x748f_82ee, 0x78a5_636f, 0x84c8_7814, 0x8cc7_0208,
    0x90be_fffa, 0xa450_6ceb, 0xbef9_a3f7, 0xc671_78f2,
];

impl Default for Sha256 {
    fn default() -> Self {
        Self::new()
    }
}

impl Sha256 {
    /// Create a new SHA-256 hasher.
    #[must_use]
    pub fn new() -> Self {
        Self {
            state: SHA256_IV,
            buf: [0u8; 64],
            buf_len: 0,
            total_bits: 0,
        }
    }

    fn compress(state: &mut [u32; 8], block: &[u8; 64]) {
        let mut w = [0u32; 64];
        for (i, chunk) in block.chunks_exact(4).enumerate() {
            w[i] = u32::from_be_bytes([chunk[0], chunk[1], chunk[2], chunk[3]]);
        }
        for i in 16..64 {
            let s0 = w[i - 15].rotate_right(7) ^ w[i - 15].rotate_right(18) ^ (w[i - 15] >> 3);
            let s1 = w[i - 2].rotate_right(17) ^ w[i - 2].rotate_right(19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16]
                .wrapping_add(s0)
                .wrapping_add(w[i - 7])
                .wrapping_add(s1);
        }

        let [mut a, mut b, mut c, mut d, mut e, mut f, mut g, mut h] = *state;

        for i in 0..64 {
            let s1 = e.rotate_right(6) ^ e.rotate_right(11) ^ e.rotate_right(25);
            let ch = (e & f) ^ ((!e) & g);
            let temp1 = h
                .wrapping_add(s1)
                .wrapping_add(ch)
                .wrapping_add(SHA256_K[i])
                .wrapping_add(w[i]);
            let s0 = a.rotate_right(2) ^ a.rotate_right(13) ^ a.rotate_right(22);
            let maj = (a & b) ^ (a & c) ^ (b & c);
            let temp2 = s0.wrapping_add(maj);

            h = g;
            g = f;
            f = e;
            e = d.wrapping_add(temp1);
            d = c;
            c = b;
            b = a;
            a = temp1.wrapping_add(temp2);
        }

        state[0] = state[0].wrapping_add(a);
        state[1] = state[1].wrapping_add(b);
        state[2] = state[2].wrapping_add(c);
        state[3] = state[3].wrapping_add(d);
        state[4] = state[4].wrapping_add(e);
        state[5] = state[5].wrapping_add(f);
        state[6] = state[6].wrapping_add(g);
        state[7] = state[7].wrapping_add(h);
    }

    /// Feed input bytes into the hasher.
    pub fn update(&mut self, mut data: &[u8]) {
        self.total_bits = self.total_bits.wrapping_add((data.len() as u64).wrapping_mul(8));

        if self.buf_len > 0 {
            let need = 64 - self.buf_len;
            let take = need.min(data.len());
            self.buf[self.buf_len..self.buf_len + take].copy_from_slice(&data[..take]);
            self.buf_len += take;
            data = &data[take..];

            if self.buf_len == 64 {
                let block = self.buf;
                Self::compress(&mut self.state, &block);
                self.buf_len = 0;
            }
        }

        while data.len() >= 64 {
            let mut block = [0u8; 64];
            block.copy_from_slice(&data[..64]);
            Self::compress(&mut self.state, &block);
            data = &data[64..];
        }

        if !data.is_empty() {
            self.buf[..data.len()].copy_from_slice(data);
            self.buf_len = data.len();
        }
    }

    /// Finalize and return the 32-byte SHA-256 digest.
    #[must_use]
    pub fn finalize(mut self) -> [u8; 32] {
        self.buf[self.buf_len] = 0x80;
        self.buf_len += 1;

        if self.buf_len > 56 {
            for b in &mut self.buf[self.buf_len..] {
                *b = 0;
            }
            let block = self.buf;
            Self::compress(&mut self.state, &block);
            self.buf = [0u8; 64];
            self.buf_len = 0;
        } else {
            for b in &mut self.buf[self.buf_len..56] {
                *b = 0;
            }
        }

        self.buf[56..64].copy_from_slice(&self.total_bits.to_be_bytes());
        let block = self.buf;
        Self::compress(&mut self.state, &block);

        let mut out = [0u8; 32];
        for (i, &word) in self.state.iter().enumerate() {
            out[i * 4..i * 4 + 4].copy_from_slice(&word.to_be_bytes());
        }
        out
    }

    /// Convenience one-shot digest.
    #[must_use]
    pub fn digest(data: &[u8]) -> [u8; 32] {
        let mut h = Self::new();
        h.update(data);
        h.finalize()
    }
}

fn hex_nibble(b: u8) -> Result<u8, SecError> {
    match b {
        b'0'..=b'9' => Ok(b - b'0'),
        b'a'..=b'f' => Ok(b - b'a' + 10),
        b'A'..=b'F' => Ok(b - b'A' + 10),
        _ => Err(SecError::Invalid),
    }
}

/// Parse a 64-character hex SHA-256 digest into 32 raw bytes.
pub fn parse_sha256_hex(hex: &str) -> Result<[u8; 32], SecError> {
    let bytes = hex.as_bytes();
    if bytes.len() != 64 {
        return Err(SecError::Invalid);
    }
    let mut out = [0u8; 32];
    for i in 0..32 {
        let hi = hex_nibble(bytes[i * 2])?;
        let lo = hex_nibble(bytes[i * 2 + 1])?;
        out[i] = (hi << 4) | lo;
    }
    Ok(out)
}

/// Compute SHA-256 of a file by streaming in 16 KiB chunks.
pub fn sha256_file(path: &Path) -> Result<[u8; 32], io::Error> {
    let mut file = File::open(path)?;
    let mut hasher = Sha256::new();
    let mut buf = [0u8; 16 * 1024];
    loop {
        let n = file.read(&mut buf)?;
        if n == 0 {
            break;
        }
        hasher.update(&buf[..n]);
    }
    Ok(hasher.finalize())
}

/// Verify a file's SHA-256 digest against `expected_hex` using constant-time comparison.
pub fn sha256_verify_file(path: &Path, expected_hex: &str) -> Result<(), SecError> {
    let expected = parse_sha256_hex(expected_hex)?;
    let actual = sha256_file(path).map_err(|_| SecError::Io)?;
    if ct_eq(&actual, &expected) {
        Ok(())
    } else {
        Err(SecError::Mismatch)
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::fs;
    use std::time::{SystemTime, UNIX_EPOCH};

    fn to_hex(bytes: &[u8; 32]) -> String {
        let mut s = String::with_capacity(64);
        for b in bytes {
            use std::fmt::Write;
            let _ = write!(&mut s, "{b:02x}");
        }
        s
    }

    #[test]
    fn test_sha256_nist_vectors() {
        assert_eq!(
            to_hex(&Sha256::digest(b"")),
            "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"
        );
        assert_eq!(
            to_hex(&Sha256::digest(b"abc")),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
        );
        assert_eq!(
            to_hex(&Sha256::digest(
                b"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq"
            )),
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"
        );
    }

    #[test]
    fn test_sha256_verify_file_and_ct_eq() {
        let ts = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .expect("clock")
            .as_nanos();
        let path = std::env::temp_dir().join(format!("alrios_sec_test_{ts}.bin"));
        fs::write(&path, b"abc").expect("write temp file");

        let expected = "BA7816BF8F01CFEA414140DE5DAE2223B00361A396177A9CB410FF61F20015AD";
        assert_eq!(sha256_verify_file(&path, expected), Ok(()));

        let wrong = "007816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad";
        assert_eq!(sha256_verify_file(&path, wrong), Err(SecError::Mismatch));
        assert_eq!(sha256_verify_file(&path, "not-hex"), Err(SecError::Invalid));

        let _ = fs::remove_file(&path);
        assert_eq!(sha256_verify_file(&path, expected), Err(SecError::Io));

        assert!(ct_eq(b"secret", b"secret"));
        assert!(!ct_eq(b"secret", b"secreT"));
        assert!(!ct_eq(b"secret", b"short"));
    }

    #[test]
    fn test_validate_app_name() {
        assert_eq!(validate_app_name("arsynth"), Ok(()));
        assert_eq!(validate_app_name("opendocs-worker_1.2"), Ok(()));
        assert_eq!(validate_app_name(""), Err(SecError::Invalid));
        assert_eq!(validate_app_name("."), Err(SecError::Invalid));
        assert_eq!(validate_app_name(".."), Err(SecError::Invalid));
        assert_eq!(validate_app_name("-bad"), Err(SecError::Invalid));
        assert_eq!(validate_app_name(".hidden"), Err(SecError::Invalid));
        assert_eq!(validate_app_name("a..b"), Err(SecError::Invalid));
        assert_eq!(validate_app_name("a/b"), Err(SecError::Invalid));
        assert_eq!(validate_app_name("a\\b"), Err(SecError::Invalid));
        assert_eq!(validate_app_name("bad name"), Err(SecError::Invalid));
        assert_eq!(validate_app_name("bad\nname"), Err(SecError::Invalid));
        assert_eq!(validate_app_name(&"a".repeat(64)), Err(SecError::Invalid));
    }

    #[test]
    fn test_validate_rel_path() {
        assert_eq!(validate_rel_path("index.js"), Ok(()));
        assert_eq!(validate_rel_path("dist/server.mjs"), Ok(()));
        assert_eq!(validate_rel_path("bin/app_v1"), Ok(()));
        assert_eq!(validate_rel_path(""), Err(SecError::Invalid));
        assert_eq!(validate_rel_path("/etc/passwd"), Err(SecError::Invalid));
        assert_eq!(validate_rel_path("../escape.js"), Err(SecError::Invalid));
        assert_eq!(validate_rel_path("dist/../escape.js"), Err(SecError::Invalid));
        assert_eq!(validate_rel_path("./index.js"), Err(SecError::Invalid));
        assert_eq!(validate_rel_path("dist//index.js"), Err(SecError::Invalid));
        assert_eq!(validate_rel_path("dist\\index.js"), Err(SecError::Invalid));
        assert_eq!(validate_rel_path("C:index.js"), Err(SecError::Invalid));
        assert_eq!(validate_rel_path("index\x00.js"), Err(SecError::Invalid));
        assert_eq!(validate_rel_path("index\n.js"), Err(SecError::Invalid));
    }

    #[test]
    fn test_validate_secret_name() {
        assert_eq!(validate_secret_name("DISCORD_TOKEN"), Ok(()));
        assert_eq!(validate_secret_name("db.password-v2"), Ok(()));
        assert_eq!(validate_secret_name(""), Err(SecError::Invalid));
        assert_eq!(validate_secret_name("."), Err(SecError::Invalid));
        assert_eq!(validate_secret_name(".."), Err(SecError::Invalid));
        assert_eq!(validate_secret_name("foo..bar"), Err(SecError::Invalid));
        assert_eq!(validate_secret_name("a/b"), Err(SecError::Invalid));
        assert_eq!(validate_secret_name("KEY=VAL"), Err(SecError::Invalid));
        assert_eq!(validate_secret_name("KEY SPACE"), Err(SecError::Invalid));
        assert_eq!(validate_secret_name(&"K".repeat(64)), Err(SecError::Invalid));
    }

    #[test]
    fn test_sanitize_landlock_path() {
        assert_eq!(sanitize_landlock_path("/usr/bin/node"), Ok("/usr/bin/node".to_string()));
        assert_eq!(sanitize_landlock_path("/var/lib//alrios/data/"), Ok("/var/lib/alrios/data".to_string()));
        assert_eq!(sanitize_landlock_path("/"), Ok("/".to_string()));
        assert_eq!(sanitize_landlock_path("relative/path"), Err(SecError::Invalid));
        assert_eq!(sanitize_landlock_path("/var/../etc"), Err(SecError::Invalid));
        assert_eq!(sanitize_landlock_path("/var/./lib"), Err(SecError::Invalid));
        assert_eq!(sanitize_landlock_path("/var/\nlib"), Err(SecError::Invalid));
    }
}
