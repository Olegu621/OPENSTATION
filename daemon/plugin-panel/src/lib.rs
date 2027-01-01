//! First-party web surfaces for opt-in Plugin Host v4 extensions.
//! Only declarative, known views are mounted on the station's origin.
#[cfg(test)]
#[path = "web/accessibility/status.rs"]
mod accessibility_status;
#[cfg(any(test, target_arch = "wasm32"))]
mod character;
#[cfg(any(test, target_arch = "wasm32"))]
mod gemini_status;
#[cfg(any(test, target_arch = "wasm32"))]
#[path = "../../rust/src/catalog/policy.rs"]
mod models;
pub mod mp4;
#[cfg(any(test, target_arch = "wasm32"))]
mod ota_diagnosis;
#[cfg(any(test, target_arch = "wasm32"))]
#[path = "../../rust/src/faces/petrovich.rs"]
mod petrovich;
#[cfg(any(test, target_arch = "wasm32"))]
mod phrases;
#[cfg(any(test, target_arch = "wasm32"))]
mod picker;
#[cfg(any(test, target_arch = "wasm32"))]
mod proxy;
#[cfg(any(test, target_arch = "wasm32"))]
#[path = "../../rust/src/wake/instant/rules.rs"]
mod rules;
#[cfg(any(test, target_arch = "wasm32"))]
mod speech;
#[cfg(any(test, target_arch = "wasm32"))]
mod stereo;
#[cfg(any(test, target_arch = "wasm32"))]
mod studio;

// Compile just the shared wire module here. A Cargo path dependency outside
// this workspace also pulls in the native service graph on Linux, and gives
// LLVM different crate identifiers in each checkout.
#[path = "../../../plugins/virtual-monitor/src/lib.rs"]
pub mod protocol;

#[cfg(target_arch = "wasm32")]
mod web;
