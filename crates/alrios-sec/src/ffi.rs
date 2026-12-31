//! Thin C-ABI FFI boundary for `alrios-sec`.
//!
//! Every exported function catches unwinds and converts raw C strings safely
//! before delegating to the `#![forbid(unsafe_code)]` [`crate::core`] module.

use crate::core::{self, SecError};
use std::ffi::{c_char, c_int, CStr};
use std::panic::catch_unwind;
use std::path::Path;
use std::ptr;

pub const ALRIOS_SEC_OK: c_int = 0;
pub const ALRIOS_SEC_ERR_NULL: c_int = -1;
pub const ALRIOS_SEC_ERR_UTF8: c_int = -2;
pub const ALRIOS_SEC_ERR_INVALID: c_int = -3;
pub const ALRIOS_SEC_ERR_IO: c_int = -4;
pub const ALRIOS_SEC_ERR_MISMATCH: c_int = -5;
pub const ALRIOS_SEC_ERR_BUFFER: c_int = -6;
pub const ALRIOS_SEC_ERR_PANIC: c_int = -7;

fn map_err(err: SecError) -> c_int {
    match err {
        SecError::Invalid => ALRIOS_SEC_ERR_INVALID,
        SecError::Io => ALRIOS_SEC_ERR_IO,
        SecError::Mismatch => ALRIOS_SEC_ERR_MISMATCH,
        SecError::BufferTooSmall => ALRIOS_SEC_ERR_BUFFER,
    }
}

unsafe fn cstr_to_str<'a>(ptr: *const c_char) -> Result<&'a str, c_int> {
    if ptr.is_null() {
        return Err(ALRIOS_SEC_ERR_NULL);
    }
    // SAFETY: Caller guarantees `ptr` is a valid NUL-terminated C string.
    unsafe { CStr::from_ptr(ptr) }
        .to_str()
        .map_err(|_| ALRIOS_SEC_ERR_UTF8)
}

/// Validate an ALRIOS application name.
///
/// # Safety
/// `name` must be either null or a valid NUL-terminated C string.
#[no_mangle]
pub unsafe extern "C" fn alrios_sec_validate_app_name(name: *const c_char) -> c_int {
    catch_unwind(|| {
        let s = match unsafe { cstr_to_str(name) } {
            Ok(s) => s,
            Err(rc) => return rc,
        };
        match core::validate_app_name(s) {
            Ok(()) => ALRIOS_SEC_OK,
            Err(e) => map_err(e),
        }
    })
    .unwrap_or(ALRIOS_SEC_ERR_PANIC)
}

/// Validate a manifest relative path.
///
/// # Safety
/// `path` must be either null or a valid NUL-terminated C string.
#[no_mangle]
pub unsafe extern "C" fn alrios_sec_validate_rel_path(path: *const c_char) -> c_int {
    catch_unwind(|| {
        let s = match unsafe { cstr_to_str(path) } {
            Ok(s) => s,
            Err(rc) => return rc,
        };
        match core::validate_rel_path(s) {
            Ok(()) => ALRIOS_SEC_OK,
            Err(e) => map_err(e),
        }
    })
    .unwrap_or(ALRIOS_SEC_ERR_PANIC)
}

/// Validate a Vault secret key / filename (`^[A-Za-z0-9._-]+$`).
///
/// # Safety
/// `name` must be either null or a valid NUL-terminated C string.
#[no_mangle]
pub unsafe extern "C" fn alrios_sec_validate_secret_name(name: *const c_char) -> c_int {
    catch_unwind(|| {
        let s = match unsafe { cstr_to_str(name) } {
            Ok(s) => s,
            Err(rc) => return rc,
        };
        match core::validate_secret_name(s) {
            Ok(()) => ALRIOS_SEC_OK,
            Err(e) => map_err(e),
        }
    })
    .unwrap_or(ALRIOS_SEC_ERR_PANIC)
}

/// Verify a file's SHA-256 digest against `expected_hex` in constant time.
///
/// # Safety
/// `path` and `expected_hex` must each be either null or a valid NUL-terminated C string.
#[no_mangle]
pub unsafe extern "C" fn alrios_sec_sha256_verify_file(
    path: *const c_char,
    expected_hex: *const c_char,
) -> c_int {
    catch_unwind(|| {
        let p = match unsafe { cstr_to_str(path) } {
            Ok(s) => s,
            Err(rc) => return rc,
        };
        let hex = match unsafe { cstr_to_str(expected_hex) } {
            Ok(s) => s,
            Err(rc) => return rc,
        };
        match core::sha256_verify_file(Path::new(p), hex) {
            Ok(()) => ALRIOS_SEC_OK,
            Err(e) => map_err(e),
        }
    })
    .unwrap_or(ALRIOS_SEC_ERR_PANIC)
}

/// Sanitize and normalize an absolute Landlock root path into `out_buf`.
///
/// # Safety
/// - `path` must be either null or a valid NUL-terminated C string.
/// - If non-null, `out_buf` must point to at least `out_cap` writable bytes.
#[no_mangle]
pub unsafe extern "C" fn alrios_sec_sanitize_landlock_path(
    path: *const c_char,
    out_buf: *mut c_char,
    out_cap: usize,
) -> c_int {
    catch_unwind(|| {
        if out_buf.is_null() || out_cap == 0 {
            return ALRIOS_SEC_ERR_NULL;
        }
        let s = match unsafe { cstr_to_str(path) } {
            Ok(s) => s,
            Err(rc) => return rc,
        };
        let sanitized = match core::sanitize_landlock_path(s) {
            Ok(v) => v,
            Err(e) => return map_err(e),
        };
        let bytes = sanitized.as_bytes();
        if bytes.len() + 1 > out_cap {
            return ALRIOS_SEC_ERR_BUFFER;
        }
        // SAFETY: Caller guarantees `out_buf` is writable for `out_cap` bytes.
        unsafe {
            ptr::copy_nonoverlapping(bytes.as_ptr().cast::<c_char>(), out_buf, bytes.len());
            *out_buf.add(bytes.len()) = 0;
        }
        ALRIOS_SEC_OK
    })
    .unwrap_or(ALRIOS_SEC_ERR_PANIC)
}
