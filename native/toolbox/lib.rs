// SPDX-License-Identifier: GPL-2.0-only
//! One Rust static library per executable, even when resident speech is enabled.
use std::ffi::{CStr, OsString, c_char, c_int};

#[cfg(feature = "speech")]
pub use snajpagent_speech::*;

/// # Safety
/// BusyBox calls this exactly once in a fresh process, with argc live C strings.
/// The application and the shell never share this process with ripgrep.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rg_main(argc: c_int, argv: *const *const c_char) -> c_int {
    let mut args = Vec::new();
    for i in 1..argc {
        let arg = unsafe { CStr::from_ptr(*argv.add(i as usize)) };
        #[cfg(unix)]
        {
            use std::os::unix::ffi::OsStrExt;
            args.push(OsString::from(std::ffi::OsStr::from_bytes(arg.to_bytes())));
        }
        #[cfg(windows)]
        match arg.to_str() {
            Ok(text) => args.push(OsString::from(text)),
            Err(_) => return 2,
        }
    }
    let status = ripgrep::search_args(args);
    // The Rust runtime is embedded, so std::rt never runs its exit hook.
    let _ = std::io::Write::flush(&mut std::io::stdout());
    status
}
