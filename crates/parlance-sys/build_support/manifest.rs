// Parser and link planner for `lib/parlance-link.txt`, the link manifest
// written by the native CMake build. Pure functions only (no env, no fs, no
// processes), shared by build.rs and this crate's unit tests via #[path], so
// it uses explicit `std::` paths.
//
// Format (one directive per line, in link order):
//   cxx:<libstdc++|libc++|msvc>   first directive
//   crt:<md|mt|none>              second directive: MSVC C runtime of the archives
//   static:<name>                 -> cargo:rustc-link-lib=static=<name>
//   search:<absolute dir>         -> cargo:rustc-link-search=native=<dir>
//   system:<name>                 -> cargo:rustc-link-lib=dylib=<name>
//   framework:<name>              -> cargo:rustc-link-lib=framework=<name>
// Blank lines and lines starting with '#' are ignored; surrounding whitespace
// (including CR from CRLF files) is trimmed. Anything else is an error that
// quotes the offending line.

use std::format;
use std::path::PathBuf;
use std::string::String;
use std::vec::Vec;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum CxxRuntime {
    LibStdCxx,
    LibCxx,
    Msvc,
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Crt {
    /// /MD, the dynamic MSVC runtime (Rust's default on *-windows-msvc).
    Md,
    /// /MT, the static MSVC runtime (Rust with `+crt-static`).
    Mt,
    /// Not an MSVC build.
    None,
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub enum Link {
    Static(String),
    Search(String),
    System(String),
    Framework(String),
}

#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Manifest {
    pub cxx: CxxRuntime,
    pub crt: Crt,
    pub links: Vec<Link>,
}

/// What the build script knows about the Rust target.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct Target {
    /// `CARGO_CFG_TARGET_ENV == "msvc"`.
    pub msvc: bool,
    /// `CARGO_CFG_TARGET_FEATURE` contains `crt-static`.
    pub crt_static: bool,
    /// Feature `static-libstdcxx` is on.
    pub static_libstdcxx: bool,
    /// Directory holding `libstdc++.a`, when `static_libstdcxx` and the
    /// manifest wants libstdc++ (found by build.rs via `$CXX -print-file-name`).
    pub libstdcxx_dir: Option<PathBuf>,
}

fn valid_name(name: &str) -> bool {
    !name.is_empty() && name.chars().all(|c| c.is_ascii_alphanumeric() || matches!(c, '_' | '-' | '.' | '+'))
}

fn is_absolute(dir: &str) -> bool {
    // Accept both Unix and Windows absolute forms regardless of the host, so
    // the parser is testable everywhere.
    let b = dir.as_bytes();
    dir.starts_with('/')
        || dir.starts_with("\\\\")
        || (b.len() >= 3 && b[0].is_ascii_alphabetic() && b[1] == b':' && (b[2] == b'\\' || b[2] == b'/'))
}

pub fn parse(text: &str) -> Result<Manifest, String> {
    let mut cxx: Option<CxxRuntime> = None;
    let mut crt: Option<Crt> = None;
    let mut links = Vec::new();
    let mut seen = 0usize; // directives so far
    for (index, raw) in text.lines().enumerate() {
        let line = raw.trim();
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let lineno = index + 1;
        let bad = |why: &str| format!("line {lineno} `{line}`: {why}");
        let (key, value) = line.split_once(':').ok_or_else(|| bad("expected `<directive>:<value>`"))?;
        let (key, value) = (key.trim(), value.trim());
        seen += 1;
        match key {
            "cxx" => {
                if seen != 1 {
                    return Err(bad("`cxx:` must be the first directive (exactly once)"));
                }
                cxx = Some(match value {
                    "libstdc++" => CxxRuntime::LibStdCxx,
                    "libc++" => CxxRuntime::LibCxx,
                    "msvc" => CxxRuntime::Msvc,
                    _ => return Err(bad("unknown C++ runtime (expected libstdc++, libc++ or msvc)")),
                });
            }
            "crt" => {
                if seen != 2 {
                    return Err(bad("`crt:` must be the second directive (exactly once)"));
                }
                crt = Some(match value {
                    "md" => Crt::Md,
                    "mt" => Crt::Mt,
                    "none" => Crt::None,
                    _ => return Err(bad("unknown C runtime (expected md, mt or none)")),
                });
            }
            "static" | "system" | "framework" | "search" => {
                if cxx.is_none() || crt.is_none() {
                    return Err(bad("the manifest must start with `cxx:<runtime>` then `crt:<md|mt|none>`"));
                }
                let entry = if key == "search" {
                    if !is_absolute(value) {
                        return Err(bad("`search:` needs an absolute directory"));
                    }
                    Link::Search(String::from(value))
                } else {
                    if !valid_name(value) {
                        return Err(bad("invalid library name"));
                    }
                    let v = String::from(value);
                    match key {
                        "static" => Link::Static(v),
                        "system" => Link::System(v),
                        _ => Link::Framework(v),
                    }
                };
                links.push(entry);
            }
            _ => return Err(bad("unknown directive (expected cxx, crt, static, search, system or framework)")),
        }
    }
    let cxx = cxx.ok_or_else(|| String::from("manifest is empty: missing `cxx:<runtime>` line"))?;
    let crt = crt.ok_or_else(|| String::from("manifest has no `crt:<md|mt|none>` line (second directive)"))?;
    Ok(Manifest { cxx, crt, links })
}

/// Validates the manifest against the Rust target and returns the `cargo:`
/// lines to print, in manifest order, C++ runtime last.
pub fn plan(m: &Manifest, t: &Target) -> Result<Vec<String>, String> {
    if t.msvc {
        if m.cxx != CxxRuntime::Msvc {
            return Err(format!("the manifest is for a {:?} build but the Rust target is MSVC", m.cxx));
        }
        let want = if t.crt_static { Crt::Mt } else { Crt::Md };
        if m.crt != want {
            let (have_s, want_s) = (crt_name(m.crt), crt_name(want));
            return Err(format!(
                "C runtime mismatch: the native libraries use crt:{have_s} but this Rust target needs crt:{want_s} \
                 ({}). Rebuild native/ with -DPARLANCE_MSVC_STATIC_CRT={} or {} `crt-static` for the Rust target.",
                if t.crt_static { "target feature `crt-static` is on" } else { "target feature `crt-static` is off" },
                if t.crt_static { "ON" } else { "OFF" },
                if t.crt_static { "disable" } else { "enable" },
            ));
        }
    } else {
        if m.cxx == CxxRuntime::Msvc {
            return Err(String::from("the manifest is for an MSVC build but the Rust target is not MSVC"));
        }
        if m.crt != Crt::None {
            return Err(format!("the manifest says crt:{} but the Rust target is not MSVC", crt_name(m.crt)));
        }
    }

    let mut out: Vec<String> = m
        .links
        .iter()
        .map(|l| match l {
            Link::Static(n) => format!("cargo:rustc-link-lib=static={n}"),
            Link::Search(d) => format!("cargo:rustc-link-search=native={d}"),
            Link::System(n) => format!("cargo:rustc-link-lib=dylib={n}"),
            Link::Framework(n) => format!("cargo:rustc-link-lib=framework={n}"),
        })
        .collect();
    match m.cxx {
        CxxRuntime::Msvc => {}
        CxxRuntime::LibCxx => out.push(String::from("cargo:rustc-link-lib=dylib=c++")),
        CxxRuntime::LibStdCxx if t.static_libstdcxx => {
            let dir = t
                .libstdcxx_dir
                .as_ref()
                .ok_or_else(|| String::from("feature `static-libstdcxx` is on but libstdc++.a was not found"))?;
            out.push(format!("cargo:rustc-link-search=native={}", dir.display()));
            out.push(String::from("cargo:rustc-link-lib=static=stdc++"));
        }
        CxxRuntime::LibStdCxx => out.push(String::from("cargo:rustc-link-lib=dylib=stdc++")),
    }
    Ok(out)
}

pub fn crt_name(c: Crt) -> &'static str {
    match c {
        Crt::Md => "md",
        Crt::Mt => "mt",
        Crt::None => "none",
    }
}

/// Interprets `$CXX -print-file-name=libstdc++.a` output: GCC echoes the bare
/// name back when it cannot find the file.
pub fn libstdcxx_dir_from_print_file_name(output: &str) -> Result<PathBuf, String> {
    let path = output.trim();
    if path.is_empty() || path == "libstdc++.a" || !(path.contains('/') || path.contains('\\')) {
        return Err(format!("the compiler does not know a libstdc++.a (it printed `{path}`)"));
    }
    let p = PathBuf::from(path);
    match p.parent() {
        Some(dir) if !dir.as_os_str().is_empty() => Ok(dir.to_path_buf()),
        _ => Err(format!("cannot take the directory of `{path}`")),
    }
}
