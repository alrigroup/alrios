#![deny(unsafe_code)]
#![warn(clippy::all)]

//! Memory-safe security primitives for ALRIOS.
//!
//! All core logic in [`core`] strictly forbids `unsafe` code (`#![forbid(unsafe_code)]`).
//! Only the thin C-ABI boundary in [`ffi`] uses `unsafe` to convert raw C pointers.

pub mod core;

#[allow(unsafe_code)]
pub mod ffi;
