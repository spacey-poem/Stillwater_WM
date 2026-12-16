// libstillwater_wasm.so is never unloaded (-z nodelete): wasmtime's signal handlers and its
// compiled code must outlive the hot-reloaded interface layer that dlopens it.
fn main() {
    println!("cargo:rustc-cdylib-link-arg=-Wl,-z,nodelete");
    println!("cargo:rustc-cdylib-link-arg=-Wl,-soname,libstillwater_wasm.so");
    println!("cargo:rerun-if-changed=../../sdk/wit");
}
