//! Decides how to link the Vocaret native core. Never runs bindgen.
//!
//! 1. `VOCARET_LIB_DIR` set: link the prebuilt static libraries in that
//!    directory (or in its `lib/` subdirectory, if that is where
//!    `vocaret-link.txt` is).
//! 2. Otherwise, with feature `vendored` (default): build `native/` with CMake
//!    (Release), install into `OUT_DIR`, link from the install's `lib/`.
//!    The source is `VOCARET_NATIVE_DIR`, else `native/` inside this crate
//!    (a packaged crate: see scripts/package-native.sh), else `../../native`.
//! 3. Either way, what to link comes only from `vocaret-link.txt`.
//!
//! Feature `no-link` short-circuits everything: no link directives at all.
//!
//! `DEP_VOCARET_INCLUDE` (for downstream build scripts) is the prebuilt
//! tree's `include/` with `VOCARET_LIB_DIR`, the vendored install's
//! `include/` otherwise (the source tree only as a last resort).
//!
//! Header/bindings skew: `src/bindings.header.sha256` records the header the
//! checked-in bindings were generated from. A prebuilt `include/vocaret.h`
//! with a different hash is a build error (`VOCARET_ALLOW_HEADER_SKEW=1`
//! downgrades it to a warning); in vendored mode a mismatch with the source
//! header is a warning.

#[path = "build_support/manifest.rs"]
mod manifest;

#[path = "build_support/header_hash.rs"]
mod header_hash;

use std::env;
use std::fs;
use std::path::{Path, PathBuf};

const MANIFEST_NAME: &str = "vocaret-link.txt";

fn main() {
    println!("cargo:rerun-if-changed=build.rs");
    println!("cargo:rerun-if-changed=build_support/manifest.rs");
    println!("cargo:rerun-if-changed=build_support/header_hash.rs");
    println!("cargo:rerun-if-changed=src/bindings.header.sha256");
    println!("cargo:rerun-if-env-changed=VOCARET_LIB_DIR");
    println!("cargo:rerun-if-env-changed=VOCARET_NATIVE_DIR");
    println!("cargo:rerun-if-env-changed={ALLOW_SKEW_ENV}");

    let crate_dir = PathBuf::from(env::var_os("CARGO_MANIFEST_DIR").expect("CARGO_MANIFEST_DIR"));
    // The native sources: VOCARET_NATIVE_DIR, else `native/` inside this
    // crate (a packaged crate carries a copy, see scripts/package-native.sh),
    // else the repository layout this crate lives in.
    let native_dir = env::var_os("VOCARET_NATIVE_DIR").map(PathBuf::from).unwrap_or_else(|| {
        let packaged = crate_dir.join("native");
        if packaged.join("CMakeLists.txt").is_file() {
            packaged
        } else {
            crate_dir.join("..").join("..").join("native")
        }
    });
    let recorded = recorded_header_hash(&crate_dir);

    if env::var_os("CARGO_FEATURE_NO_LINK").is_some() {
        println!("cargo:include={}", native_dir.join("include").display());
        println!("cargo:warning=vocaret-sys: feature `no-link` is enabled; the native library is not linked");
        return;
    }

    let lib_dir = if let Some(dir) = env::var_os("VOCARET_LIB_DIR") {
        let dir = PathBuf::from(dir);
        // A build script runs in its own package directory, so a relative
        // path would be looked up inside the vocaret-sys sources.
        if !dir.is_absolute() {
            fail(&format!(
                "VOCARET_LIB_DIR={0} is a relative path; it must be absolute. \
                 In .cargo/config.toml, `VOCARET_LIB_DIR = {{ value = \"{0}\", relative = true }}` \
                 under [env] makes it relative to that file's directory.",
                dir.display()
            ));
        }
        let lib_dir = prebuilt_lib_dir(&dir);
        // The libraries are copied into this crate's output: build again when
        // a newer release is unpacked over the same directory.
        println!("cargo:rerun-if-changed={}", lib_dir.display());
        // The prebuilt tree's own header, next to lib/ (or under the given dir).
        let include = [lib_dir.parent().map(|p| p.join("include")), Some(dir.join("include"))]
            .into_iter()
            .flatten()
            .find(|d| d.join("vocaret.h").is_file());
        match include {
            Some(inc) => {
                check_header_skew(&inc.join("vocaret.h"), recorded.as_deref(), true);
                println!("cargo:include={}", inc.display());
            }
            None => println!(
                "cargo:warning=vocaret-sys: VOCARET_LIB_DIR={} has no include/vocaret.h next to lib/; \
                 DEP_VOCARET_INCLUDE is not set and the header/bindings check is skipped",
                dir.display()
            ),
        }
        lib_dir
    } else {
        let lib_dir = vendored_lib_dir(&native_dir);
        let installed = lib_dir.parent().map(|p| p.join("include")).filter(|d| d.join("vocaret.h").is_file());
        let include = installed.unwrap_or_else(|| native_dir.join("include"));
        check_header_skew(&native_dir.join("include").join("vocaret.h"), recorded.as_deref(), false);
        println!("cargo:include={}", include.display());
        lib_dir
    };

    let manifest_path = lib_dir.join(MANIFEST_NAME);
    println!("cargo:rerun-if-changed={}", manifest_path.display());
    let text = match fs::read_to_string(&manifest_path) {
        Ok(t) => t,
        Err(e) => fail(&format!(
            "cannot read the link manifest {}: {e}\n\
             The native build must install lib/{MANIFEST_NAME} next to the static libraries. \
             If VOCARET_LIB_DIR points at a prebuilt artifact, make sure it is the install \
             prefix or its lib/ directory and that the artifact includes {MANIFEST_NAME}.",
            manifest_path.display()
        )),
    };
    let manifest = match manifest::parse(&text) {
        Ok(m) => m,
        Err(e) => fail(&format!("invalid link manifest {}: {e}", manifest_path.display())),
    };

    let static_libstdcxx = env::var_os("CARGO_FEATURE_STATIC_LIBSTDCXX").is_some();
    let target = manifest::Target {
        msvc: env::var("CARGO_CFG_TARGET_ENV").map(|v| v == "msvc").unwrap_or(false),
        crt_static: target_crt_static(),
        static_libstdcxx,
        libstdcxx_dir: if static_libstdcxx && manifest.cxx == manifest::CxxRuntime::LibStdCxx {
            match find_libstdcxx_dir() {
                Ok(d) => Some(d),
                Err(e) => fail(&format!("feature `static-libstdcxx`: {e}")),
            }
        } else {
            None
        },
    };
    let lines = match manifest::plan(&manifest, &target) {
        Ok(l) => l,
        Err(e) => fail(&format!("{} does not fit this target: {e}", manifest_path.display())),
    };

    println!("cargo:rustc-link-search=native={}", lib_dir.display());
    println!("cargo:lib_dir={}", lib_dir.display());
    for line in lines {
        println!("{line}");
    }
}

const ALLOW_SKEW_ENV: &str = "VOCARET_ALLOW_HEADER_SKEW";

fn recorded_header_hash(crate_dir: &Path) -> Option<String> {
    let path = crate_dir.join("src").join("bindings.header.sha256");
    let text = fs::read_to_string(&path).ok()?;
    let hash = header_hash::parse_hash_file(&text);
    if hash.is_none() {
        println!("cargo:warning=vocaret-sys: {} has no SHA-256 line", path.display());
    }
    hash
}

/// Compares `header` with the hash the bindings were generated from.
/// `strict`: a mismatch fails the build unless VOCARET_ALLOW_HEADER_SKEW=1.
fn check_header_skew(header: &Path, recorded: Option<&str>, strict: bool) {
    let Some(recorded) = recorded else { return };
    println!("cargo:rerun-if-changed={}", header.display());
    let Ok(bytes) = fs::read(header) else { return };
    let actual = header_hash::header_hash(&bytes);
    if actual == recorded {
        return;
    }
    let message = format!(
        "header/bindings skew: {} has SHA-256 {actual} (CR bytes removed), but src/bindings.rs was generated \
         from a header with SHA-256 {recorded}. The prebuilt library and these bindings may disagree on the ABI. \
         Regenerate the bindings from that header (crates/vocaret-sys/scripts/regen-bindings.ps1 or .sh, which \
         also rewrite src/bindings.header.sha256), or use a prebuilt tree that matches. Set {ALLOW_SKEW_ENV}=1 to \
         build anyway.",
        header.display()
    );
    let allowed = env::var(ALLOW_SKEW_ENV).map(|v| v == "1" || v.eq_ignore_ascii_case("true")).unwrap_or(false);
    if strict && !allowed {
        fail(&message);
    }
    println!("cargo:warning=vocaret-sys: {message}");
}

fn target_crt_static() -> bool {
    env::var("CARGO_CFG_TARGET_FEATURE").map(|f| f.split(',').any(|x| x == "crt-static")).unwrap_or(false)
}

/// The C++ compiler for the target, looked up like the `cc` crate does.
fn target_cxx() -> String {
    let target = env::var("TARGET").unwrap_or_default();
    let host = env::var("HOST").unwrap_or_default();
    let mut keys = vec![format!("CXX_{target}"), format!("CXX_{}", target.replace('-', "_"))];
    if target != host {
        keys.push("TARGET_CXX".to_owned());
    } else {
        keys.push("HOST_CXX".to_owned());
    }
    keys.push("CXX".to_owned());
    for k in &keys {
        println!("cargo:rerun-if-env-changed={k}");
    }
    keys.iter().find_map(|k| env::var(k).ok().filter(|v| !v.trim().is_empty())).unwrap_or_else(|| "c++".to_owned())
}

fn find_libstdcxx_dir() -> Result<PathBuf, String> {
    let cxx = target_cxx();
    // CXX may carry arguments ("ccache g++", "g++ -m32").
    let mut parts = cxx.split_whitespace();
    let program = parts.next().unwrap_or("c++");
    let output =
        std::process::Command::new(program).args(parts).arg("-print-file-name=libstdc++.a").output().map_err(|e| {
            format!("could not run `{cxx} -print-file-name=libstdc++.a`: {e} (set CXX to the target's g++)")
        })?;
    if !output.status.success() {
        return Err(format!("`{cxx} -print-file-name=libstdc++.a` failed with {}", output.status));
    }
    let dir = manifest::libstdcxx_dir_from_print_file_name(&String::from_utf8_lossy(&output.stdout))
        .map_err(|e| format!("{e}; `{cxx}` has no static libstdc++ (install the libstdc++ static package, e.g. libstdc++-<ver>-dev / libstdc++-static, or set CXX)"))?;
    if !dir.join("libstdc++.a").is_file() {
        return Err(format!("{} does not contain libstdc++.a", dir.display()));
    }
    Ok(dir)
}

fn fail(message: &str) -> ! {
    eprintln!("error: vocaret-sys: {message}");
    panic!("vocaret-sys: {message}");
}

fn prebuilt_lib_dir(dir: &Path) -> PathBuf {
    if dir.join(MANIFEST_NAME).is_file() {
        return dir.to_path_buf();
    }
    let lib = dir.join("lib");
    if lib.join(MANIFEST_NAME).is_file() {
        return lib;
    }
    fail(&format!(
        "VOCARET_LIB_DIR={} contains no {MANIFEST_NAME} (looked in it and in its lib/ subdirectory)",
        dir.display()
    ))
}

/// Watch the native sources without watching CMake build trees inside them.
#[cfg_attr(not(feature = "vendored"), allow(dead_code))]
fn watch_native_sources(native_dir: &Path) {
    let Ok(entries) = fs::read_dir(native_dir) else {
        return;
    };
    for entry in entries.flatten() {
        let name = entry.file_name();
        let name = name.to_string_lossy();
        if name.starts_with("build") || name.starts_with('.') || name == "dist" {
            continue;
        }
        println!("cargo:rerun-if-changed={}", entry.path().display());
    }
}

#[cfg(feature = "vendored")]
fn vendored_lib_dir(native_dir: &Path) -> PathBuf {
    if !native_dir.join("CMakeLists.txt").is_file() {
        fail(&format!(
            "no CMakeLists.txt in {} (set VOCARET_NATIVE_DIR to the native source directory, \
             or VOCARET_LIB_DIR to a prebuilt install)",
            native_dir.display()
        ));
    }
    watch_native_sources(native_dir);

    // Built to match the Rust target's CRT, so plan() can never see a mismatch.
    let static_crt = target_crt_static();

    let mut config = cmake::Config::new(native_dir);
    config
        .profile("Release")
        .define("VOCARET_MSVC_STATIC_CRT", if static_crt { "ON" } else { "OFF" })
        // Typed: an untyped `-DCMAKE_INSTALL_LIBDIR=lib` is turned into an
        // absolute path under the build dir when native/ declares it as a
        // PATH cache entry, and the libraries then land outside `<prefix>/lib`.
        .define("CMAKE_INSTALL_LIBDIR:PATH", "lib")
        .define("BUILD_SHARED_LIBS", "OFF")
        // Only the libraries are needed here.
        .define("VOCARET_BUILD_TESTS", "OFF")
        .define("VOCARET_BUILD_CLI", "OFF");
    // VOCARET_WHISPER=OFF builds the fake backend only (fast CI/test builds).
    println!("cargo:rerun-if-env-changed=VOCARET_WHISPER");
    // Always passed (default ON): the CMake cache in OUT_DIR would otherwise
    // keep a previous OFF after the variable is unset.
    config.define("VOCARET_WHISPER", env::var("VOCARET_WHISPER").unwrap_or_else(|_| "ON".to_owned()));
    config.build().join("lib")
}

#[cfg(not(feature = "vendored"))]
fn vendored_lib_dir(_native_dir: &Path) -> PathBuf {
    fail(
        "VOCARET_LIB_DIR is not set and the `vendored` feature is disabled, so there is nothing \
         to link. Set VOCARET_LIB_DIR to a prebuilt Vocaret install (or its lib/ directory), \
         enable the `vendored` feature to build native/ with CMake, or enable `no-link`.",
    )
}
