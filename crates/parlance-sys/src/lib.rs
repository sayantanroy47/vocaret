//! Raw FFI bindings to the Parlance native core (`native/include/parlance.h`).
//!
//! This crate only declares the C ABI and decides how to link it (see the
//! crate README / `build.rs`). Use the `parlance` crate for a safe API.
//!
//! The bindings in `src/bindings.rs` are pregenerated with bindgen and checked
//! in; they are never generated at build time. Regenerate them with
//! `scripts/regen-bindings.ps1` (or `.sh`) after any header change.
//!
//! C enums are exposed as plain integer constants (`PARLANCE_*`) of an integer
//! type alias, never as Rust enums, so an unexpected value coming from C can
//! never be undefined behaviour on the Rust side. Enum-typed struct fields are
//! `int32_t` in the header itself.
//!
//! # Features
//! - `vendored` (default): build `native/` with CMake when `PARLANCE_LIB_DIR`
//!   is not set.
//! - `static-libstdcxx`: link libstdc++ statically when the native build
//!   reports `cxx:libstdc++`.
//! - `no-link`: emit no link directives at all (type-checking, docs).
#![no_std]
#![allow(non_camel_case_types, non_upper_case_globals, non_snake_case)]
#![allow(clippy::all)]

#[allow(clippy::undocumented_unsafe_blocks, unsafe_op_in_unsafe_fn)]
#[rustfmt::skip]
mod bindings;

pub use bindings::*;

// The header's `parlance_*_init(ptr)` are `static inline` wrappers around the
// exported `parlance_*_init_sized(ptr, sizeof(*ptr))`; bindgen does not bind
// inline functions, so these are their Rust equivalents.
macro_rules! init_wrapper {
    ($(#[$doc:meta])* $name:ident, $sized:ident, $ty:ty) => {
        $(#[$doc])*
        ///
        /// # Safety
        /// `ptr` must point to writable memory for one value of the struct.
        #[inline]
        pub unsafe fn $name(ptr: *mut $ty) {
            // SAFETY: forwarded from this function's contract; the size is
            // the size of the struct in these bindings' header.
            unsafe { $sized(ptr, core::mem::size_of::<$ty>()) }
        }
    };
}

init_wrapper!(
    /// `parlance_engine_config_init`: defaults with `struct_size = size_of::<parlance_engine_config>()`.
    parlance_engine_config_init,
    parlance_engine_config_init_sized,
    parlance_engine_config
);
init_wrapper!(
    /// `parlance_model_config_init`: defaults with `struct_size = size_of::<parlance_model_config>()`.
    parlance_model_config_init,
    parlance_model_config_init_sized,
    parlance_model_config
);
init_wrapper!(
    /// `parlance_context_init`: defaults with `struct_size = size_of::<parlance_context>()`.
    parlance_context_init,
    parlance_context_init_sized,
    parlance_context
);
init_wrapper!(
    /// `parlance_session_config_init`: defaults (including the nested context)
    /// with `struct_size = size_of::<parlance_session_config>()`.
    parlance_session_config_init,
    parlance_session_config_init_sized,
    parlance_session_config
);

/// The checked-in `bindings.rs` source text.
///
/// Tests (here and in the `parlance` crate) scan it for `PARLANCE_ERR_*`
/// constants so that a status code added to the header cannot go unmapped.
#[doc(hidden)]
pub const BINDINGS_SOURCE: &str = include_str!("bindings.rs");

#[cfg(test)]
extern crate std;

#[cfg(test)]
#[path = "../build_support/manifest.rs"]
#[allow(dead_code)]
mod manifest;

#[cfg(test)]
#[path = "../build_support/header_hash.rs"]
mod header_hash;

#[cfg(test)]
mod tests {
    use super::*;
    use std::vec::Vec;

    #[test]
    fn status_constants_are_extracted() {
        let names: Vec<&str> = BINDINGS_SOURCE
            .lines()
            .filter_map(|l| l.strip_prefix("pub const "))
            .filter(|l| l.contains(": parlance_status ="))
            .filter_map(|l| l.split(':').next())
            .collect();
        assert!(names.contains(&"PARLANCE_OK"));
        assert!(names.contains(&"PARLANCE_ERR_INTERNAL"));
        assert_eq!(names.iter().filter(|n| n.starts_with("PARLANCE_ERR_")).count(), 17);
    }

    #[test]
    fn constants_match_header() {
        assert_eq!(PARLANCE_ABI_VERSION, 1);
        assert_eq!(PARLANCE_WAIT_FOREVER, u32::MAX);
        assert_eq!(PARLANCE_LEVEL_BANDS, 8);
        assert_eq!(PARLANCE_ERR_OVERRUN, 23);
        assert_eq!(PARLANCE_COMMIT_OFF, u32::MAX);
        assert_eq!(core::mem::size_of::<parlance_session_config>(), 144);
        assert_eq!(core::mem::size_of::<parlance_event>(), 160);
        assert_eq!(core::mem::size_of::<parlance_model_info>(), 160);
        assert_eq!(
            PARLANCE_CLEANUP_DEFAULT,
            PARLANCE_CLEANUP_FILLERS
                | PARLANCE_CLEANUP_REPEATS
                | PARLANCE_CLEANUP_HYGIENE
                | PARLANCE_CLEANUP_SELF_CORRECTION
                | PARLANCE_CLEANUP_SPOKEN_SYMBOLS
                | PARLANCE_CLEANUP_COMMANDS
        );
        assert_eq!(PARLANCE_CLEANUP_SPOKEN_SYMBOLS, 0x40);
        assert_eq!(PARLANCE_CLEANUP_OFF, 0x8000_0000);
        assert_eq!(PARLANCE_ENDPOINT_OPEN_OFF, u32::MAX);
        assert_eq!((PARLANCE_JOIN_FIRST, PARLANCE_JOIN_SENTENCE, PARLANCE_JOIN_CONTINUE), (0, 1, 2));
        assert_eq!((PARLANCE_JOIN_NONE, PARLANCE_JOIN_REPLACE), (3, 4));
        assert_eq!(PARLANCE_WORD_FLAG_REMOVED, 4);
    }

    use manifest::{parse, plan, Crt, CxxRuntime, Link, Target};
    use std::string::{String, ToString};

    const WINDOWS: &str = "cxx:msvc\r\ncrt:md\r\nstatic:parlance\r\nstatic:whisper\r\nstatic:ggml\r\nstatic:ggml-cpu\r\nstatic:ggml-base\r\nsystem:advapi32\r\n";
    const LINUX: &str = "cxx:libstdc++\ncrt:none\nstatic:parlance\nstatic:whisper\nstatic:ggml\nstatic:ggml-cpu\nstatic:ggml-base\nsystem:m\nsystem:dl\nsystem:pthread\n";
    // Synthetic: Apple + Metal/Accelerate + a Homebrew search dir.
    const MACOS_GPU: &str = "# generated\ncxx:libc++\ncrt:none\nstatic:parlance\nstatic:whisper\nstatic:ggml\nstatic:ggml-metal\nstatic:ggml-blas\nstatic:ggml-cpu\nstatic:ggml-base\nsearch:/opt/homebrew/lib\nframework:Accelerate\nframework:Metal\nframework:Foundation\nsystem:objc\n";
    // Synthetic: Windows Vulkan build with an SDK search dir.
    const WINDOWS_VULKAN: &str = "cxx:msvc\ncrt:mt\nstatic:parlance\nstatic:whisper\nstatic:ggml\nstatic:ggml-vulkan\nstatic:ggml-cpu\nstatic:ggml-base\nsearch:C:/VulkanSDK/1.3.296.0/Lib\nsystem:vulkan-1\nsystem:advapi32\n";

    fn msvc(crt_static: bool) -> Target {
        Target { msvc: true, crt_static, static_libstdcxx: false, libstdcxx_dir: None }
    }
    fn unix() -> Target {
        Target { msvc: false, crt_static: false, static_libstdcxx: false, libstdcxx_dir: None }
    }
    fn lines(v: &[&str]) -> Vec<String> {
        v.iter().map(|s| s.to_string()).collect()
    }

    #[test]
    fn windows_manifest() {
        let m = parse(WINDOWS).unwrap();
        assert_eq!((m.cxx, m.crt), (CxxRuntime::Msvc, Crt::Md));
        assert_eq!(
            plan(&m, &msvc(false)).unwrap(),
            lines(&[
                "cargo:rustc-link-lib=static=parlance",
                "cargo:rustc-link-lib=static=whisper",
                "cargo:rustc-link-lib=static=ggml",
                "cargo:rustc-link-lib=static=ggml-cpu",
                "cargo:rustc-link-lib=static=ggml-base",
                "cargo:rustc-link-lib=dylib=advapi32",
            ])
        );
        let err = plan(&m, &msvc(true)).unwrap_err();
        assert!(
            err.contains("crt:md") && err.contains("crt:mt") && err.contains("PARLANCE_MSVC_STATIC_CRT=ON"),
            "{err}"
        );
        assert!(plan(&m, &unix()).unwrap_err().contains("MSVC"));
    }

    #[test]
    fn windows_gpu_manifest_with_search_and_static_crt() {
        let m = parse(WINDOWS_VULKAN).unwrap();
        assert_eq!(m.crt, Crt::Mt);
        assert!(m.links.contains(&Link::Search("C:/VulkanSDK/1.3.296.0/Lib".into())));
        let p = plan(&m, &msvc(true)).unwrap();
        let search = p.iter().position(|l| l == "cargo:rustc-link-search=native=C:/VulkanSDK/1.3.296.0/Lib").unwrap();
        let vk = p.iter().position(|l| l == "cargo:rustc-link-lib=dylib=vulkan-1").unwrap();
        assert!(search < vk);
        assert!(plan(&m, &msvc(false)).unwrap_err().contains("PARLANCE_MSVC_STATIC_CRT=OFF"));
    }

    #[test]
    fn linux_manifest() {
        let m = parse(LINUX).unwrap();
        assert_eq!((m.cxx, m.crt), (CxxRuntime::LibStdCxx, Crt::None));
        let p = plan(&m, &unix()).unwrap();
        assert_eq!(p.first().map(|s| s.as_str()), Some("cargo:rustc-link-lib=static=parlance"));
        assert_eq!(
            p.get(5..).unwrap(),
            &lines(&[
                "cargo:rustc-link-lib=dylib=m",
                "cargo:rustc-link-lib=dylib=dl",
                "cargo:rustc-link-lib=dylib=pthread",
                "cargo:rustc-link-lib=dylib=stdc++",
            ])[..]
        );
        // static-libstdcxx: search dir + static archive, last.
        let mut t = unix();
        t.static_libstdcxx = true;
        assert!(plan(&m, &t).unwrap_err().contains("libstdc++.a"));
        t.libstdcxx_dir = Some("/usr/lib/gcc/x86_64-linux-gnu/11".into());
        let p = plan(&m, &t).unwrap();
        assert_eq!(
            p.get(p.len() - 2..).unwrap(),
            &lines(&[
                "cargo:rustc-link-search=native=/usr/lib/gcc/x86_64-linux-gnu/11",
                "cargo:rustc-link-lib=static=stdc++",
            ])[..]
        );
        assert!(plan(&m, &msvc(false)).unwrap_err().contains("MSVC"));
    }

    #[test]
    fn macos_gpu_manifest() {
        let m = parse(MACOS_GPU).unwrap();
        assert_eq!(m.cxx, CxxRuntime::LibCxx);
        let p = plan(&m, &unix()).unwrap();
        assert!(p.contains(&"cargo:rustc-link-search=native=/opt/homebrew/lib".to_string()));
        assert!(p.contains(&"cargo:rustc-link-lib=framework=Metal".to_string()));
        assert!(p.contains(&"cargo:rustc-link-lib=dylib=objc".to_string()));
        assert_eq!(p.last().map(|s| s.as_str()), Some("cargo:rustc-link-lib=dylib=c++"));
        // static-libstdcxx does not apply to libc++.
        let mut t = unix();
        t.static_libstdcxx = true;
        assert_eq!(plan(&m, &t).unwrap().last().map(|s| s.as_str()), Some("cargo:rustc-link-lib=dylib=c++"));
    }

    #[test]
    fn manifest_rejects_bad_input_quoting_the_line() {
        for (text, needle) in [
            ("", "empty"),
            ("static:parlance\n", "`static:parlance`"),
            ("cxx:gnu\n", "`cxx:gnu`"),
            ("cxx:msvc\n", "crt"),
            ("cxx:msvc\nstatic:parlance\n", "`static:parlance`"),
            ("cxx:msvc\ncrt:dynamic\n", "`crt:dynamic`"),
            ("cxx:msvc\ncrt:md\ndylib:foo\n", "line 3 `dylib:foo`: unknown directive"),
            ("cxx:msvc\ncrt:md\nstatic:\n", "invalid library name"),
            ("cxx:msvc\ncrt:md\ncxx:msvc\n", "first directive"),
            ("cxx:msvc\ncrt:md\ncrt:md\n", "second directive"),
            ("cxx:msvc\ncrt:md\nsearch:relative/dir\n", "absolute"),
            ("cxx:msvc\ncrt:md\njust some words\n", "`just some words`"),
        ] {
            let err = parse(text).unwrap_err();
            assert!(err.contains(needle), "{text:?}: {err}");
        }
    }

    #[test]
    fn sha256_known_vectors() {
        use super::header_hash::{hex, sha256};
        assert_eq!(hex(&sha256(b"")), "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
        assert_eq!(hex(&sha256(b"abc")), "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
        // Two blocks (56..64 byte padding edge) and a long input.
        assert_eq!(
            hex(&sha256(b"abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq")),
            "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1"
        );
        let million_a = std::vec![b'a'; 1_000_000];
        assert_eq!(hex(&sha256(&million_a)), "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");
    }

    #[test]
    fn header_hash_ignores_line_endings() {
        use super::header_hash::{header_hash, hex, sha256};
        let lf = b"#ifndef P\n#define P 1\n#endif\n";
        let crlf = b"#ifndef P\r\n#define P 1\r\n#endif\r\n";
        assert_eq!(header_hash(lf), header_hash(crlf));
        assert_eq!(header_hash(lf), hex(&sha256(lf)));
        assert_ne!(header_hash(lf), header_hash(b"#ifndef P\n#define P 2\n#endif\n"));
    }

    #[test]
    fn hash_file_parsing_and_checked_in_file() {
        use super::header_hash::parse_hash_file;
        let h = "6984fe52f7f1bedd9c781b89bbd906f9c70316216448dafb81b8ba63919df4aa";
        assert_eq!(parse_hash_file(&std::format!("# comment\r\n{h}  parlance.h\r\n")).as_deref(), Some(h));
        assert_eq!(parse_hash_file(&h.to_uppercase()).as_deref(), Some(h));
        assert!(parse_hash_file("# only a comment\n").is_none());
        assert!(parse_hash_file("abc  parlance.h\n").is_none());
        let checked_in = include_str!("bindings.header.sha256");
        assert!(parse_hash_file(checked_in).is_some(), "src/bindings.header.sha256 must hold a SHA-256");
    }

    #[test]
    fn print_file_name_interpretation() {
        use manifest::libstdcxx_dir_from_print_file_name as f;
        assert_eq!(
            f("/usr/lib/gcc/x86_64-linux-gnu/11/libstdc++.a\n").unwrap(),
            std::path::PathBuf::from("/usr/lib/gcc/x86_64-linux-gnu/11")
        );
        assert!(f("libstdc++.a\n").is_err()); // gcc echoes the name when not found
        assert!(f("").is_err());
    }
}
