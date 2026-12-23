// SPDX-License-Identifier: BSD-2-Clause-Patent
//! The probe as a host program (the tablet's is main.c over the static library): m2vprobe LOADER
fn main() {
    let loader = std::env::args().nth(1).unwrap_or_else(|| "libvulkan.so.1".into());
    let c = std::ffi::CString::new(loader).unwrap();
    // SAFETY: a NUL-terminated string.
    std::process::exit(unsafe { t30_m2v_probe::t30_m2v_probe(c.as_ptr()) });
}
