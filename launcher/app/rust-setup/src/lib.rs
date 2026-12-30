//! OpenStation first-run views. The station owns the stage and revision.
#![deny(unsafe_op_in_unsafe_fn)]
#[cfg(target_os = "android")]
mod android;
pub mod art;
pub mod matrix;
pub mod model;
#[cfg(any(test, target_os = "android"))]
mod narration;
#[allow(dead_code)]
#[path = "../../../../daemon/rust/src/setup/motion.rs"]
mod motion;
#[cfg(any(test, target_os = "android"))]
mod render;
#[cfg(test)]
mod tests;
#[cfg(not(target_arch = "wasm32"))]
pub mod tv;
#[cfg(target_arch = "wasm32")]
mod web;
#[cfg(not(target_arch = "wasm32"))]
pub mod wire;
