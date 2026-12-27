//! Authenticated encryption (AES-256-GCM) for plugin KV storage entries.
//!
//! On-disk format:
//!   "SWKV1\0" (6 bytes) | nonce (12 bytes) | ciphertext (N bytes) | tag (16 bytes)
//!
//! Associated data binds each entry to its plugin id and key name so ciphertexts cannot be
//! swapped across plugins or renamed between keys.
//!
//! `libcrypto` (OpenSSL 3 or 4) is opened at run time, matching `system/storage/keystore.cpp`, so
//! release binaries stay portable across distributions without pulling extra Rust crypto crates.

use std::ffi::{c_char, c_int, c_void, CStr};
use std::sync::OnceLock;

pub const MAGIC: &[u8; 6] = b"SWKV1\0";
pub const KEY_LEN: usize = 32;
pub const NONCE_LEN: usize = 12;
pub const TAG_LEN: usize = 16;
pub const OVERHEAD: usize = MAGIC.len() + NONCE_LEN + TAG_LEN;

// OpenSSL EVP_CTRL_GCM_* constants (unchanged across OpenSSL 1.x / 3.x / 4.x).
const EVP_CTRL_GCM_SET_IVLEN: c_int = 0x9;
const EVP_CTRL_GCM_GET_TAG: c_int = 0x10;
const EVP_CTRL_GCM_SET_TAG: c_int = 0x11;

type CtxNewFn = unsafe extern "C" fn() -> *mut c_void;
type CtxFreeFn = unsafe extern "C" fn(*mut c_void);
type CtxCtrlFn = unsafe extern "C" fn(*mut c_void, c_int, c_int, *mut c_void) -> c_int;
type InitExFn = unsafe extern "C" fn(*mut c_void, *const c_void, *mut c_void, *const u8, *const u8) -> c_int;
type UpdateFn = unsafe extern "C" fn(*mut c_void, *mut u8, *mut c_int, *const u8, c_int) -> c_int;
type FinalExFn = unsafe extern "C" fn(*mut c_void, *mut u8, *mut c_int) -> c_int;
type CipherFn = unsafe extern "C" fn() -> *const c_void;

struct LibCrypto {
    ctx_new: CtxNewFn,
    ctx_free: CtxFreeFn,
    ctx_ctrl: CtxCtrlFn,
    enc_init: InitExFn,
    enc_update: UpdateFn,
    enc_final: FinalExFn,
    dec_init: InitExFn,
    dec_update: UpdateFn,
    dec_final: FinalExFn,
    aes_256_gcm: CipherFn,
}

unsafe impl Sync for LibCrypto {}
unsafe impl Send for LibCrypto {}

unsafe fn load_sym<T>(handle: *mut c_void, name: &CStr) -> Option<T> {
    let p = libc::dlsym(handle, name.as_ptr());
    if p.is_null() {
        None
    } else {
        Some(std::mem::transmute_copy(&p))
    }
}

fn libcrypto() -> Result<&'static LibCrypto, String> {
    static LIB: OnceLock<Option<LibCrypto>> = OnceLock::new();
    LIB.get_or_init(|| unsafe {
        for name in [c"libcrypto.so.4", c"libcrypto.so.3"] {
            let h = libc::dlopen(name.as_ptr() as *const c_char, libc::RTLD_NOW | libc::RTLD_LOCAL);
            if h.is_null() {
                continue;
            }
            let loaded = (|| {
                Some(LibCrypto {
                    ctx_new: load_sym(h, c"EVP_CIPHER_CTX_new")?,
                    ctx_free: load_sym(h, c"EVP_CIPHER_CTX_free")?,
                    ctx_ctrl: load_sym(h, c"EVP_CIPHER_CTX_ctrl")?,
                    enc_init: load_sym(h, c"EVP_EncryptInit_ex")?,
                    enc_update: load_sym(h, c"EVP_EncryptUpdate")?,
                    enc_final: load_sym(h, c"EVP_EncryptFinal_ex")?,
                    dec_init: load_sym(h, c"EVP_DecryptInit_ex")?,
                    dec_update: load_sym(h, c"EVP_DecryptUpdate")?,
                    dec_final: load_sym(h, c"EVP_DecryptFinal_ex")?,
                    aes_256_gcm: load_sym(h, c"EVP_aes_256_gcm")?,
                })
            })();
            if let Some(lib) = loaded {
                return Some(lib);
            }
            libc::dlclose(h);
        }
        None
    })
    .as_ref()
    .ok_or_else(|| "OpenSSL libcrypto (libcrypto.so.4 or .so.3) is not installed".to_string())
}

/// Overwrites memory in a way the compiler may not optimize away.
pub fn wipe(buf: &mut [u8]) {
    if !buf.is_empty() {
        unsafe { libc::explicit_bzero(buf.as_mut_ptr() as *mut c_void, buf.len()) };
    }
}

/// A 256-bit key wiped automatically when dropped.
pub struct ZeroizingKey(pub [u8; KEY_LEN]);

impl Drop for ZeroizingKey {
    fn drop(&mut self) {
        wipe(&mut self.0);
    }
}

pub fn is_encrypted(bytes: &[u8]) -> bool {
    bytes.starts_with(MAGIC)
}

pub fn entry_aad(plugin_id: &str, key: &str) -> Vec<u8> {
    let mut aad = Vec::with_capacity(MAGIC.len() + plugin_id.len() + 1 + key.len());
    aad.extend_from_slice(MAGIC);
    aad.extend_from_slice(plugin_id.as_bytes());
    aad.push(0);
    aad.extend_from_slice(key.as_bytes());
    aad
}

fn fill_random(buf: &mut [u8]) -> Result<(), String> {
    let mut off = 0;
    while off < buf.len() {
        let n = unsafe { libc::getrandom(buf[off..].as_mut_ptr() as *mut c_void, buf.len() - off, 0) };
        if n < 0 {
            let err = std::io::Error::last_os_error();
            if err.kind() == std::io::ErrorKind::Interrupted {
                continue;
            }
            return Err(format!("getrandom failed: {err}"));
        }
        if n == 0 {
            return Err("getrandom returned no bytes".to_string());
        }
        off += n as usize;
    }
    Ok(())
}

/// Encrypts `plaintext` with AES-256-GCM under `key` and `aad`.
pub fn seal(key: &[u8; KEY_LEN], aad: &[u8], plaintext: &[u8]) -> Result<Vec<u8>, String> {
    if plaintext.len() > c_int::MAX as usize || aad.len() > c_int::MAX as usize {
        return Err("KV entry too large".to_string());
    }
    let lib = libcrypto()?;
    let mut nonce = [0u8; NONCE_LEN];
    fill_random(&mut nonce)?;

    let mut out = Vec::with_capacity(OVERHEAD + plaintext.len());
    out.extend_from_slice(MAGIC);
    out.extend_from_slice(&nonce);
    let ct_start = out.len();
    out.resize(ct_start + plaintext.len(), 0);
    let mut tag = [0u8; TAG_LEN];

    let ok = unsafe {
        let ctx = (lib.ctx_new)();
        if ctx.is_null() {
            return Err("EVP_CIPHER_CTX_new failed".to_string());
        }
        let mut n: c_int = 0;
        let mut ok = (lib.enc_init)(ctx, (lib.aes_256_gcm)(), std::ptr::null_mut(), std::ptr::null(), std::ptr::null()) == 1
            && (lib.ctx_ctrl)(ctx, EVP_CTRL_GCM_SET_IVLEN, NONCE_LEN as c_int, std::ptr::null_mut()) == 1
            && (lib.enc_init)(ctx, std::ptr::null(), std::ptr::null_mut(), key.as_ptr(), nonce.as_ptr()) == 1;
        if ok && !aad.is_empty() {
            ok = (lib.enc_update)(ctx, std::ptr::null_mut(), &mut n, aad.as_ptr(), aad.len() as c_int) == 1;
        }
        let mut total = 0usize;
        if ok && !plaintext.is_empty() {
            ok = (lib.enc_update)(
                ctx,
                out[ct_start..].as_mut_ptr(),
                &mut n,
                plaintext.as_ptr(),
                plaintext.len() as c_int,
            ) == 1;
            total = n.max(0) as usize;
        }
        if ok {
            let mut fin_n: c_int = 0;
            ok = (lib.enc_final)(ctx, out[ct_start + total..].as_mut_ptr(), &mut fin_n) == 1;
            total += fin_n.max(0) as usize;
        }
        if ok {
            ok = (lib.ctx_ctrl)(ctx, EVP_CTRL_GCM_GET_TAG, TAG_LEN as c_int, tag.as_mut_ptr() as *mut c_void) == 1;
        }
        (lib.ctx_free)(ctx);
        ok && total == plaintext.len()
    };
    if !ok {
        wipe(&mut out);
        return Err("AES-256-GCM encryption failed".to_string());
    }
    out.extend_from_slice(&tag);
    Ok(out)
}

/// Verifies and decrypts an `SWKV1\0` entry produced by `seal`.
pub fn open(key: &[u8; KEY_LEN], aad: &[u8], file: &[u8]) -> Result<Vec<u8>, String> {
    if file.len() < OVERHEAD || !is_encrypted(file) {
        return Err("not an encrypted KV entry".to_string());
    }
    let ct_len = file.len() - OVERHEAD;
    if ct_len > c_int::MAX as usize || aad.len() > c_int::MAX as usize {
        return Err("KV entry too large".to_string());
    }
    let lib = libcrypto()?;
    let nonce = &file[MAGIC.len()..MAGIC.len() + NONCE_LEN];
    let ct = &file[MAGIC.len() + NONCE_LEN..file.len() - TAG_LEN];
    let mut tag = [0u8; TAG_LEN];
    tag.copy_from_slice(&file[file.len() - TAG_LEN..]);

    let mut plain = vec![0u8; ct_len];
    let ok = unsafe {
        let ctx = (lib.ctx_new)();
        if ctx.is_null() {
            return Err("EVP_CIPHER_CTX_new failed".to_string());
        }
        let mut n: c_int = 0;
        let mut ok = (lib.dec_init)(ctx, (lib.aes_256_gcm)(), std::ptr::null_mut(), std::ptr::null(), std::ptr::null()) == 1
            && (lib.ctx_ctrl)(ctx, EVP_CTRL_GCM_SET_IVLEN, NONCE_LEN as c_int, std::ptr::null_mut()) == 1
            && (lib.dec_init)(ctx, std::ptr::null(), std::ptr::null_mut(), key.as_ptr(), nonce.as_ptr()) == 1;
        if ok && !aad.is_empty() {
            ok = (lib.dec_update)(ctx, std::ptr::null_mut(), &mut n, aad.as_ptr(), aad.len() as c_int) == 1;
        }
        let mut total = 0usize;
        if ok && ct_len > 0 {
            ok = (lib.dec_update)(ctx, plain.as_mut_ptr(), &mut n, ct.as_ptr(), ct_len as c_int) == 1;
            total = n.max(0) as usize;
        }
        if ok {
            ok = (lib.ctx_ctrl)(ctx, EVP_CTRL_GCM_SET_TAG, TAG_LEN as c_int, tag.as_mut_ptr() as *mut c_void) == 1;
        }
        if ok {
            let mut fin_n: c_int = 0;
            ok = (lib.dec_final)(ctx, plain[total..].as_mut_ptr(), &mut fin_n) == 1;
            total += fin_n.max(0) as usize;
        }
        (lib.ctx_free)(ctx);
        ok && total == ct_len
    };
    if !ok {
        wipe(&mut plain);
        return Err("KV entry authentication failed".to_string());
    }
    Ok(plain)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn roundtrip_and_tamper() {
        let key = [0x42u8; KEY_LEN];
        let wrong_key = [0x43u8; KEY_LEN];
        let aad = entry_aad("dev.test.app", "token");
        let wrong_aad = entry_aad("dev.test.app", "other");
        let plain = b"super secret value";

        let sealed = seal(&key, &aad, plain).expect("seal");
        assert!(is_encrypted(&sealed));
        assert_eq!(sealed.len(), OVERHEAD + plain.len());
        assert!(!sealed.windows(plain.len()).any(|w| w == plain));

        let opened = open(&key, &aad, &sealed).expect("open");
        assert_eq!(opened, plain);

        // Fresh nonce per seal.
        let sealed2 = seal(&key, &aad, plain).expect("seal2");
        assert_ne!(&sealed[MAGIC.len()..MAGIC.len() + NONCE_LEN], &sealed2[MAGIC.len()..MAGIC.len() + NONCE_LEN]);

        // Wrong key, wrong AAD, tampered nonce/ciphertext/tag, truncation must all fail.
        assert!(open(&wrong_key, &aad, &sealed).is_err());
        assert!(open(&key, &wrong_aad, &sealed).is_err());
        for idx in [0, MAGIC.len(), MAGIC.len() + NONCE_LEN, sealed.len() - 1] {
            let mut bad = sealed.clone();
            bad[idx] ^= 1;
            assert!(open(&key, &aad, &bad).is_err(), "tamper at {idx} must fail");
        }
        assert!(open(&key, &aad, &sealed[..OVERHEAD - 1]).is_err());
    }

    #[test]
    fn empty_value() {
        let key = [0x11u8; KEY_LEN];
        let aad = entry_aad("dev.test.empty", "k");
        let sealed = seal(&key, &aad, b"").expect("seal empty");
        assert_eq!(sealed.len(), OVERHEAD);
        assert_eq!(open(&key, &aad, &sealed).expect("open empty"), b"");
    }
}
