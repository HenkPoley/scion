//! The C interface (src/readers.h): raw pointers become slices here, once, and everything past this file is safe Rust.

use crate::macho::{self, Cmd, Export, Image};
use alloc::vec::Vec;
use core::ffi::{c_char, c_void};

/// # Safety
/// `p` points to `n` readable bytes (or `n` is 0).
unsafe fn bytes<'a>(p: *const u8, n: usize) -> &'a [u8] {
    if n == 0 || p.is_null() { &[] } else { unsafe { core::slice::from_raw_parts(p, n) } }
}

/// See `pick_slice`. # Safety: `f` points to `n` readable bytes; `off` and `len` are writable.
#[no_mangle]
pub unsafe extern "C" fn scion_macho_slice(f: *const u8, n: usize, want: u32, off: *mut usize, len: *mut usize) -> bool {
    match macho::pick_slice(unsafe { bytes(f, n) }, want) {
        Some((o, l)) => { unsafe { *off = o; *len = l; } true }
        None => false,
    }
}

/// See `only_i386`. # Safety: `f` points to `n` readable bytes.
#[no_mangle]
pub unsafe extern "C" fn scion_macho_only_i386(f: *const u8, n: usize) -> bool { macho::only_i386(unsafe { bytes(f, n) }) }

#[repr(C)]
pub struct ScionMachoLayout { pub lo: u64, pub hi: u64, pub arm: bool }

/// The load commands, reported one by one to `cmd(ctx, kind, value)` with the kinds of src/readers.h. Returns an error,
/// or null with `out` filled in. # Safety: `m` points to `n` readable bytes; `out` is writable.
#[no_mangle]
pub unsafe extern "C" fn scion_macho_commands(m: *const u8, n: usize, ctx: *mut c_void, cmd: extern "C" fn(*mut c_void, u32, u64),
                                              out: *mut ScionMachoLayout) -> *const c_char {
    let r = macho::commands(unsafe { bytes(m, n) }, |c| {
        let (k, v) = match c {
            Cmd::Segment(o) => (1, o as u64),
            Cmd::DyldInfo(o) => (2, o as u64),
            Cmd::ChainedFixups(o) => (3, o as u64),
            Cmd::ExportsTrie(o) => (4, o as u64),
            Cmd::Main(e) => (5, e),
            Cmd::UnixThread(pc) => (6, pc),
            Cmd::Dylib { name, weak: false, reexport: false } => (7, name as u64),
            Cmd::Dylib { name, weak: true, .. } => (8, name as u64),
            Cmd::Dylib { name, .. } => (9, name as u64),
            Cmd::IdDylib(o) => (10, o as u64),
            Cmd::Rpath(o) => (11, o as u64),
        };
        cmd(ctx, k, v);
    });
    match r {
        Ok(l) => { unsafe { *out = ScionMachoLayout { lo: l.lo, hi: l.hi, arm: l.arm } }; core::ptr::null() }
        Err(e) => e.as_ptr(),
    }
}

/// The export trie: `sym(ctx, name, len, value, absolute)` and `reexport(ctx, name, len, ordinal, import, len)` per
/// entry; false when malformed. # Safety: `t` points to `n` readable bytes.
#[no_mangle]
pub unsafe extern "C" fn scion_macho_exports(t: *const u8, n: usize, ctx: *mut c_void,
                                             sym: extern "C" fn(*mut c_void, *const u8, usize, u64, bool),
                                             reexport: extern "C" fn(*mut c_void, *const u8, usize, i32, *const u8, usize)) -> bool {
    macho::exports(unsafe { bytes(t, n) }, |e| match e {
        Export::Symbol { name, value, absolute } => sym(ctx, name.as_ptr(), name.len(), value, absolute),
        Export::Reexport { name, ordinal, import } => reexport(ctx, name.as_ptr(), name.len(), ordinal, import.as_ptr(), import.len()),
    })
}

/// What `scion_macho_link` needs: the mapped image, its segments and its fixups as they are in the file.
#[repr(C)]
pub struct ScionMachoLink {
    pub mem: *mut u8, pub size: usize, pub slide: i64, pub mh_rt: u64,
    pub segs: *const u64, pub nsegs: usize,
    /// LC_DYLD_CHAINED_FIXUPS' data, or null
    pub chained: *const u8, pub chained_n: usize,
    /// LC_DYLD_INFO's streams, when `dyld_info`
    pub dyld_info: bool,
    pub rebase: *const u8, pub rebase_n: usize,
    pub bind: *const u8, pub bind_n: usize,
    pub lazy: *const u8, pub lazy_n: usize,
    /// (ctx, library ordinal, NUL-terminated name, weak) -> address
    pub ctx: *mut c_void,
    pub resolve: extern "C" fn(*mut c_void, i32, *const c_char, bool) -> u64,
}

/// Rebases and binds a mapped image. Returns an error, or null.
/// # Safety: every pointer in `l` points to as many valid bytes as its count says; `mem` is writable and no one else
/// touches it during the call.
#[no_mangle]
pub unsafe extern "C" fn scion_macho_link(l: *const ScionMachoLink) -> *const c_char {
    let l = unsafe { &*l };
    let mut im = Image {
        mem: if l.size == 0 || l.mem.is_null() { &mut [] } else { unsafe { core::slice::from_raw_parts_mut(l.mem, l.size) } },
        base: l.mem as u64, slide: l.slide, mh_rt: l.mh_rt,
        segs: if l.nsegs == 0 { Vec::new() } else { unsafe { core::slice::from_raw_parts(l.segs, l.nsegs) }.to_vec() },
    };
    /* names come from the file followed by their NUL; the empty name (no symbol set yet) is a static "" */
    let mut resolve = |ord: i32, name: &[u8], weak: bool| {
        let p = if name.is_empty() { c"".as_ptr() } else { name.as_ptr().cast() };
        (l.resolve)(l.ctx, ord, p, weak)
    };
    let r = if !l.chained.is_null() {
        macho::chained(&mut im, unsafe { bytes(l.chained, l.chained_n) }, &mut resolve)
    } else if l.dyld_info {
        (if l.slide != 0 { macho::rebase(&mut im, unsafe { bytes(l.rebase, l.rebase_n) }) } else { Ok(()) })
            .and_then(|_| macho::bind(&mut im, unsafe { bytes(l.bind, l.bind_n) }, false, &mut resolve))
            .and_then(|_| macho::bind(&mut im, unsafe { bytes(l.lazy, l.lazy_n) }, true, &mut resolve))
    } else { Ok(()) };
    r.err().map_or(core::ptr::null(), |e| e.as_ptr())
}

/// A property list, reported once it has been read whole: `ev(ctx, kind, bytes, len)` with kind 1 a string, 2 the
/// start of an array, 3 of a dictionary, 4 the end of either, 5 a dictionary key (each value follows its key). False
/// (and nothing reported) when it is not a property list. # Safety: `f` points to `n` readable bytes.
#[no_mangle]
pub unsafe extern "C" fn scion_plist_parse(f: *const u8, n: usize, ctx: *mut c_void, ev: extern "C" fn(*mut c_void, u32, *const u8, usize)) -> bool {
    use crate::plist::Value;
    fn walk(v: &Value, ctx: *mut c_void, ev: extern "C" fn(*mut c_void, u32, *const u8, usize)) {
        match v {
            Value::Str(s) => ev(ctx, 1, s.as_ptr(), s.len()),
            Value::Array(a) => { ev(ctx, 2, core::ptr::null(), 0); for x in a { walk(x, ctx, ev); } ev(ctx, 4, core::ptr::null(), 0); }
            Value::Dict(d) => {
                ev(ctx, 3, core::ptr::null(), 0);
                for (k, x) in d { ev(ctx, 5, k.as_ptr(), k.len()); walk(x, ctx, ev); }
                ev(ctx, 4, core::ptr::null(), 0);
            }
        }
    }
    let Some(v) = crate::plist::parse(unsafe { bytes(f, n) }) else { return false };
    walk(&v, ctx, ev);
    true
}

/// The PNG images of an .icns, one per width: `png(ctx, width, offset, length)`. # Safety: `f` points to `n` readable bytes.
#[no_mangle]
pub unsafe extern "C" fn scion_icns_pngs(f: *const u8, n: usize, ctx: *mut c_void, png: extern "C" fn(*mut c_void, u32, usize, usize)) {
    for (w, off, len) in crate::icns::pngs(unsafe { bytes(f, n) }) { png(ctx, w, off, len); }
}

/// The functions of a metallib with their bitcode: `func(ctx, name, len, offset, length)`. Returns an error, or null.
/// # Safety: `d` points to `n` readable bytes.
#[no_mangle]
pub unsafe extern "C" fn scion_metallib_functions(d: *const u8, n: usize, ctx: *mut c_void,
                                                  func: extern "C" fn(*mut c_void, *const u8, usize, usize, usize)) -> *const c_char {
    match crate::metallib::functions(unsafe { bytes(d, n) }) {
        Ok(fs) => { for f in fs { func(ctx, f.name.as_ptr(), f.name.len(), f.bitcode.0, f.bitcode.1); } core::ptr::null() }
        Err(e) => e.as_ptr(),
    }
}
