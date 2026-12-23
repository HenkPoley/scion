//! Mach-O: universal slices, load commands, the export trie and the fixups (rebase and bind opcodes, chained fixups).
//! src/dyld.cpp maps and links images with them; tests/fuzz/fuzz_macho.cpp runs the whole path on generated files.

use alloc::{vec, vec::Vec};

pub const CPU_X86_64: u32 = 0x0100_0007;
pub const CPU_ARM64: u32 = 0x0100_000c;
pub const CPU_I386: u32 = 7;
pub const MH_MAGIC_32: u32 = 0xfeed_face;
const MH_MAGIC_64: u32 = 0xfeed_facf;
const FAT_CIGAM: u32 = 0xbeba_feca;
const MH_SIZE: usize = 32;
const LC_SEGMENT_64: u32 = 0x19;
const LC_UNIXTHREAD: u32 = 0x5;
const LC_DYLD_INFO_ONLY: u32 = 0x8000_0022;
const LC_MAIN: u32 = 0x8000_0028;
const LC_DYLD_EXPORTS_TRIE: u32 = 0x8000_0033;
const LC_DYLD_CHAINED_FIXUPS: u32 = 0x8000_0034;
const LC_LOAD_DYLIB: u32 = 0xc;
const LC_ID_DYLIB: u32 = 0xd;
const LC_LOAD_WEAK_DYLIB: u32 = 0x8000_0018;
const LC_REEXPORT_DYLIB: u32 = 0x8000_001f;
const LC_LAZY_LOAD_DYLIB: u32 = 0x20;
const LC_LOAD_UPWARD_DYLIB: u32 = 0x8000_0023;
const LC_RPATH: u32 = 0x8000_001c;
const SEG_SIZE: usize = 72;
const SECT_SIZE: usize = 80;

pub type Error = &'static core::ffi::CStr;

/* little-endian reads that fail instead of going past the end */
fn bytes<const N: usize>(b: &[u8], at: usize) -> Option<[u8; N]> { b.get(at..at.checked_add(N)?)?.try_into().ok() }
fn u16_at(b: &[u8], at: usize) -> Option<u16> { bytes(b, at).map(u16::from_le_bytes) }
fn u32_at(b: &[u8], at: usize) -> Option<u32> { bytes(b, at).map(u32::from_le_bytes) }
fn u64_at(b: &[u8], at: usize) -> Option<u64> { bytes(b, at).map(u64::from_le_bytes) }
fn be32_at(b: &[u8], at: usize) -> Option<u32> { bytes(b, at).map(u32::from_be_bytes) }
/// `len` bytes at `off` lie inside `size`
fn inside(off: u64, len: u64, size: u64) -> bool { off <= size && len <= size - off }

/// A byte stream: ULEB128/SLEB128 numbers and NUL-terminated strings. A read past the end sets `bad`.
struct Rd<'a> { b: &'a [u8], p: usize, bad: bool }
impl<'a> Rd<'a> {
    fn new(b: &'a [u8]) -> Self { Rd { b, p: 0, bad: false } }
    fn more(&self) -> bool { self.p < self.b.len() }
    fn byte(&mut self) -> Option<u8> { let v = *self.b.get(self.p)?; self.p += 1; Some(v) }
    fn uleb(&mut self) -> u64 {
        let mut r = 0u64;
        let mut s = 0;
        loop {
            let Some(b) = self.byte().filter(|_| s <= 63) else { self.bad = true; return 0 };
            r |= u64::from(b & 0x7f) << s;
            if b & 0x80 == 0 { return r; }
            s += 7;
        }
    }
    fn sleb(&mut self) -> i64 {
        let mut r = 0u64;
        let mut s = 0;
        loop {
            let Some(b) = self.byte().filter(|_| s <= 63) else { self.bad = true; return 0 };
            r |= u64::from(b & 0x7f) << s;
            s += 7;
            if b & 0x80 == 0 {
                if s < 64 && b & 0x40 != 0 { r |= !0u64 << s; }
                return r as i64;
            }
        }
    }
    /// a NUL-terminated string, without the NUL (which follows it in the buffer)
    fn str(&mut self) -> &'a [u8] {
        let rest = &self.b[self.p.min(self.b.len())..];
        match rest.iter().position(|&c| c == 0) {
            Some(z) => { self.p += z + 1; &rest[..z] }
            None => { self.bad = true; self.p = self.b.len(); &[] }
        }
    }
}

/// The slice to load from a file: `want` is the CPU type to require, or 0 to prefer x86_64 (arm64 otherwise).
/// Returns its offset and length in the file.
pub fn pick_slice(f: &[u8], want: u32) -> Option<(usize, usize)> {
    if f.len() < MH_SIZE { return None; }
    let n = f.len() as u64;
    if u32_at(f, 0)? == FAT_CIGAM {
        let k = be32_at(f, 4)? as u64;
        let mut fallback = None;
        let mut i = 0u64;
        while i < k && 8 + i * 20 + 20 <= n {
            let e = (8 + i * 20) as usize;
            i += 1;
            let (cpu, off, size) = (be32_at(f, e)?, be32_at(f, e + 8)?, be32_at(f, e + 12)?);
            if !inside(off.into(), size.into(), n) || (size as usize) < MH_SIZE || off & 7 != 0 { continue; }
            if if want != 0 { cpu == want } else { cpu == CPU_X86_64 } { return Some((off as usize, size as usize)); }
            if want == 0 && cpu == CPU_ARM64 { fallback = Some((off as usize, size as usize)); }
        }
        return fallback;
    }
    if u32_at(f, 0)? != MH_MAGIC_64 { return None; }
    (want == 0 || u32_at(f, 4)? == want).then_some((0, f.len()))
}

/// Whether the only Intel or ARM code in a file is 32-bit Intel code (Mac OS X 10.4 to 10.14): src/i386 runs that.
pub fn only_i386(f: &[u8]) -> bool {
    if u32_at(f, 0) != Some(FAT_CIGAM) { return u32_at(f, 0) == Some(MH_MAGIC_32) && u32_at(f, 4) == Some(CPU_I386); }
    let k = be32_at(f, 4).unwrap_or(0) as usize;
    let cpus = || (0..k.min(64)).map_while(|i| be32_at(f, 8 + i * 20));
    cpus().any(|c| c == CPU_I386) && !cpus().any(|c| c == CPU_X86_64 || c == CPU_ARM64)
}

/// What a load command gives the loader. Offsets are from the start of the slice.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Cmd {
    /// an LC_SEGMENT_64 (its sections checked against it when it is mapped)
    Segment(usize),
    DyldInfo(usize),
    ChainedFixups(usize),
    ExportsTrie(usize),
    /// LC_MAIN's entry offset from __TEXT
    Main(u64),
    /// LC_UNIXTHREAD's pc
    UnixThread(u64),
    /// a dependency's name (a NUL-terminated string at this offset), weak or re-exported
    Dylib { name: usize, weak: bool, reexport: bool },
    IdDylib(usize),
    Rpath(usize),
}

/// The address range of the slice's mapped segments and its architecture.
#[derive(Debug, PartialEq, Eq)]
pub struct Layout { pub lo: u64, pub hi: u64, pub arm: bool }

/// The load commands of a slice: every offset and size checked against the slice, every name inside its command.
pub fn commands(m: &[u8], mut visit: impl FnMut(Cmd)) -> Result<Layout, Error> {
    let n = m.len() as u64;
    let (Some(cputype), Some(ncmds), Some(sizeofcmds)) = (u32_at(m, 4), u32_at(m, 16), u32_at(m, 20)) else { return Err(c"truncated load commands") };
    if !inside(MH_SIZE as u64, sizeofcmds.into(), n) { return Err(c"truncated load commands"); }
    let arm = cputype == CPU_ARM64;
    let end = MH_SIZE + sizeofcmds as usize;
    let (mut lo, mut hi) = (u64::MAX, 0u64);
    let mut lc = MH_SIZE;
    for _ in 0..ncmds {
        if end - lc < 8 { return Err(c"truncated load command"); }
        let c = &m[lc..end];
        let (cmd, sz) = (u32_at(c, 0).unwrap_or(0), u32_at(c, 4).unwrap_or(0) as usize);
        if sz < 8 || sz > c.len() || sz & 7 != 0 { return Err(c"bad load command size"); }   /* 8-aligned in 64-bit files */
        let c = &c[..sz];
        /* an lc_str: offset at +8, the string inside the command */
        let name = || -> Option<usize> {
            let at = u32_at(c, 8)? as usize;
            c.get(at..)?.contains(&0).then_some(lc + at)
        };
        match cmd {
            LC_SEGMENT_64 => {
                if sz < SEG_SIZE { return Err(c"bad segment"); }
                let g = |o| u64_at(c, o).unwrap_or(0);
                let (vmaddr, vmsize, fileoff, filesize) = (g(24), g(32), g(40), g(48));
                let (maxprot, initprot, nsects) = (u32_at(c, 56).unwrap_or(0), u32_at(c, 60).unwrap_or(0), u32_at(c, 64).unwrap_or(0));
                if nsects as usize > (sz - SEG_SIZE) / SECT_SIZE { return Err(c"bad section count"); }
                if !inside(fileoff, filesize, n) || vmaddr >> 47 != 0 || vmsize >> 40 != 0 { return Err(c"bad segment range"); }
                /* segments with no access are not mapped (Go's __DWARF has a file size and no memory size): their sections
                   are never looked at */
                if maxprot != 0 {
                    if filesize > vmsize { return Err(c"segment larger in the file than in memory"); }
                    for k in 0..nsects as usize {
                        let s = SEG_SIZE + k * SECT_SIZE;
                        let (addr, size) = (u64_at(c, s + 32).unwrap_or(0), u64_at(c, s + 40).unwrap_or(0));
                        if addr < vmaddr || !inside(addr - vmaddr, size, vmsize) { return Err(c"section outside its segment"); }
                    }
                }
                visit(Cmd::Segment(lc));
                let pagezero = maxprot == 0 && initprot == 0 && c[8..24].starts_with(b"__PAGEZERO");
                if !pagezero { lo = lo.min(vmaddr); hi = hi.max(vmaddr + vmsize); }
            }
            LC_DYLD_INFO_ONLY => {
                if sz < 48 { return Err(c"bad dyld info"); }
                let f = |o| u64::from(u32_at(c, o).unwrap_or(0));
                if !(8..48).step_by(8).all(|o| inside(f(o), f(o + 4), n)) { return Err(c"dyld info outside the file"); }
                visit(Cmd::DyldInfo(lc));
            }
            LC_DYLD_CHAINED_FIXUPS | LC_DYLD_EXPORTS_TRIE => {
                if sz < 16 { return Err(c"bad linkedit command"); }
                let (off, size) = (u32_at(c, 8).unwrap_or(0), u32_at(c, 12).unwrap_or(0));
                if !inside(off.into(), size.into(), n) || off & 7 != 0 { return Err(c"linkedit data outside the file"); }
                visit(if cmd == LC_DYLD_CHAINED_FIXUPS { Cmd::ChainedFixups(lc) } else { Cmd::ExportsTrie(lc) });
            }
            LC_MAIN => {
                if sz < 16 { return Err(c"bad LC_MAIN"); }
                visit(Cmd::Main(u64_at(c, 8).unwrap_or(0)));
            }
            LC_LOAD_DYLIB | LC_LOAD_WEAK_DYLIB | LC_REEXPORT_DYLIB | LC_LAZY_LOAD_DYLIB | LC_LOAD_UPWARD_DYLIB => {
                let Some(name) = name() else { return Err(c"bad dylib name") };
                visit(Cmd::Dylib { name, weak: cmd == LC_LOAD_WEAK_DYLIB, reexport: cmd == LC_REEXPORT_DYLIB });
            }
            LC_ID_DYLIB => visit(Cmd::IdDylib(name().ok_or(c"bad dylib id")?)),
            LC_RPATH => visit(Cmd::Rpath(name().ok_or(c"bad rpath")?)),
            LC_UNIXTHREAD => {   /* flavor, count, then the registers: rip is x86_64's 17th, pc arm64's 33rd */
                if sz < 16 + 8 * if arm { 33 } else { 17 } { return Err(c"bad LC_UNIXTHREAD"); }
                visit(Cmd::UnixThread(u64_at(c, 16 + 8 * if arm { 32 } else { 16 }).unwrap_or(0)));
            }
            _ => {}
        }
        lc += sz;
    }
    if lo >= hi { return Err(c"no segments"); }
    if hi - lo > 1 << 36 { return Err(c"image too large"); }
    Ok(Layout { lo, hi, arm })
}

/// An entry of the export trie.
#[derive(Debug, PartialEq, Eq)]
pub enum Export<'a> {
    /// an address: from the mach header, or absolute
    Symbol { name: &'a [u8], value: u64, absolute: bool },
    /// re-exported from the dependency of this ordinal, under `import` (empty: the same name)
    Reexport { name: &'a [u8], ordinal: i32, import: &'a [u8] },
}

/// Walks the export trie. Nodes are visited at most once each (a crafted trie could loop), names are capped; false
/// when the trie is malformed (the exports visited so far stand).
pub fn exports(trie: &[u8], mut visit: impl FnMut(Export)) -> bool {
    let size = trie.len();
    let mut st: Vec<(usize, Vec<u8>)> = vec![(0, Vec::new())];
    let mut seen = vec![false; size];
    while let Some((off, prefix)) = st.pop() {
        if off >= size || seen[off] || prefix.len() > 4096 { return false; }
        seen[off] = true;
        let mut r = Rd::new(&trie[off..]);
        let term = r.uleb();
        if r.bad || term > (r.b.len() - r.p) as u64 { return false; }
        let children = r.p + term as usize;
        if term != 0 {
            let mut t = Rd::new(&r.b[r.p..children]);
            let flags = t.uleb();
            if flags & 0x08 != 0 { /* EXPORT_SYMBOL_FLAGS_REEXPORT: ordinal + optional import name */
                let ordinal = t.uleb() as i32;
                let import = t.str();
                if t.bad { return false; }
                visit(Export::Reexport { name: &prefix, ordinal, import });
            } else {
                let value = t.uleb(); /* ponytail: STUB_AND_RESOLVER exports use the stub address */
                if t.bad { return false; }
                visit(Export::Symbol { name: &prefix, value, absolute: flags & 3 == 2 });
            }
        }
        let mut c = Rd::new(&r.b[children..]);
        let Some(nc) = c.byte() else { return false };
        for _ in 0..nc {
            let edge = c.str();
            let child = c.uleb();
            if c.bad { return false; }
            let mut p = prefix.clone();
            p.extend_from_slice(edge);
            st.push((usize::try_from(child).unwrap_or(usize::MAX), p));
        }
    }
    true
}

/// A mapped image to fix up: its memory and where the segments went.
pub struct Image<'m> {
    /// the image's memory, from its lowest segment
    pub mem: &'m mut [u8],
    /// the runtime address of `mem[0]`
    pub base: u64,
    pub slide: i64,
    /// runtime address of the mach header (the start of __TEXT)
    pub mh_rt: u64,
    /// every LC_SEGMENT_64's vmaddr, in order (segment indexes in the opcodes count them all)
    pub segs: Vec<u64>,
}
impl Image<'_> {
    /// the offset in `mem` of the 8-byte slot at unslid address `a`, if it lies inside the image
    fn slot(&self, a: u64) -> Option<usize> {
        let off = a.wrapping_sub(self.base.wrapping_sub(self.slide as u64));
        (self.mem.len() >= 8 && off <= (self.mem.len() - 8) as u64).then_some(off as usize)
    }
    fn get(&self, at: usize) -> u64 { u64_at(self.mem, at).unwrap_or(0) }
    fn put(&mut self, at: usize, v: u64) { self.mem[at..at + 8].copy_from_slice(&v.to_le_bytes()); }
}

/// Finds an imported symbol: (library ordinal, name, weak) -> address, 0 for a weak import nobody provides. The name
/// is followed by a NUL in the buffer it comes from.
pub type Resolve<'r> = dyn FnMut(i32, &[u8], bool) -> u64 + 'r;

/// Applies rebase opcodes (LC_DYLD_INFO's rebase stream): slots holding unslid addresses move by the slide.
pub fn rebase(im: &mut Image, ops: &[u8]) -> Result<(), Error> {
    let mut r = Rd::new(ops);
    let mut addr = 0u64;
    let fix = |im: &mut Image, a: u64| -> Result<(), Error> {
        let at = im.slot(a).ok_or(c"rebase outside the image")?;
        im.put(at, im.get(at).wrapping_add(im.slide as u64));
        Ok(())
    };
    while r.more() {
        let b = r.byte().unwrap_or(0);
        let (op, imm) = (b & 0xf0, b & 0x0f);
        match op {
            0x00 => return Ok(()),
            0x10 => {}
            0x20 => addr = im.segs.get(imm as usize).ok_or(c"bad segment index")?.wrapping_add(r.uleb()),
            0x30 => addr = addr.wrapping_add(r.uleb()),
            0x40 => addr = addr.wrapping_add(u64::from(imm) * 8),
            0x50 => for _ in 0..imm { fix(im, addr)?; addr = addr.wrapping_add(8); },
            0x60 => { let mut n = r.uleb(); while n > 0 && !r.bad { fix(im, addr)?; addr = addr.wrapping_add(8); n -= 1; } }
            0x70 => { fix(im, addr)?; addr = addr.wrapping_add(8).wrapping_add(r.uleb()); }
            0x80 => {
                let (mut n, skip) = (r.uleb(), r.uleb());
                while n > 0 && !r.bad { fix(im, addr)?; addr = addr.wrapping_add(8).wrapping_add(skip); n -= 1; }
            }
            _ => return Err(c"unknown rebase opcode"),
        }
        if r.bad { return Err(c"truncated rebase info"); }
    }
    Ok(())
}

/// Applies bind opcodes (LC_DYLD_INFO's bind or lazy-bind stream; the lazy one has a DONE after each symbol).
pub fn bind(im: &mut Image, ops: &[u8], lazy: bool, resolve: &mut Resolve) -> Result<(), Error> {
    struct Sym<'a> { ord: i32, name: &'a [u8], weak: bool, addend: i64 }
    fn at(im: &mut Image, addr: u64, s: &Sym, resolve: &mut Resolve) -> Result<(), Error> {
        let at = im.slot(addr).ok_or(c"bind outside the image")?;
        let v = resolve(s.ord, s.name, s.weak);
        im.put(at, if v != 0 { v.wrapping_add(s.addend as u64) } else { 0 });
        Ok(())
    }
    let mut r = Rd::new(ops);
    let mut addr = 0u64;
    let mut s = Sym { ord: 0, name: &[], weak: false, addend: 0 };
    while r.more() {
        let b = r.byte().unwrap_or(0);
        let (op, imm) = (b & 0xf0, b & 0x0f);
        match op {
            0x00 => if !lazy { return Ok(()) },
            0x10 => s.ord = imm.into(),
            0x20 => s.ord = r.uleb() as i32,
            0x30 => s.ord = if imm != 0 { i32::from((0xf0 | imm) as i8) } else { 0 },
            0x50 => {}
            0x40 => { s.weak = imm & 1 != 0; s.name = r.str(); }
            0x60 => s.addend = r.sleb(),
            0x70 => addr = im.segs.get(imm as usize).ok_or(c"bad segment index")?.wrapping_add(r.uleb()),
            0x80 => addr = addr.wrapping_add(r.uleb()),
            0x90 => { at(im, addr, &s, resolve)?; addr = addr.wrapping_add(8); }
            0xA0 => { at(im, addr, &s, resolve)?; addr = addr.wrapping_add(8).wrapping_add(r.uleb()); }
            0xB0 => { at(im, addr, &s, resolve)?; addr = addr.wrapping_add(8 + u64::from(imm) * 8); }
            0xC0 => {
                let (mut n, skip) = (r.uleb(), r.uleb());
                while n > 0 && !r.bad { at(im, addr, &s, resolve)?; addr = addr.wrapping_add(8).wrapping_add(skip); n -= 1; }
            }
            _ => return Err(c"unknown bind opcode"),
        }
        if r.bad { return Err(c"truncated bind info"); }
    }
    Ok(())
}

/// Applies LC_DYLD_CHAINED_FIXUPS (`fx`, its data in the file) to the mapped image: pointer formats
/// DYLD_CHAINED_PTR_64 (2) and _64_OFFSET (6).
pub fn chained(im: &mut Image, fx: &[u8], resolve: &mut Resolve) -> Result<(), Error> {
    let size = fx.len() as u64;
    if size < 28 { return Err(c"truncated chained fixups header"); }
    let h = |o| u32_at(fx, o).unwrap_or(0);
    let (starts_off, imports_off, symbols_off, nimports, ifmt) = (h(4), h(8), h(12), h(16), h(20));
    if !(1..=3).contains(&ifmt) { return Err(c"unknown chained import format"); }
    let width = [4u64, 8, 16][ifmt as usize - 1];
    if !inside(imports_off.into(), u64::from(nimports) * width, size) || u64::from(symbols_off) > size || imports_off & 3 != 0 {
        return Err(c"chained imports outside the fixups");
    }
    let mut targets = Vec::with_capacity(nimports as usize);
    for i in 0..nimports as usize {
        let e = imports_off as usize + i * width as usize;
        let (name_off, weak, ord, add) = match ifmt {
            1 | 2 => {
                let v = h(e);
                let o = v & 0xff; /* 0xF0..0xFF are the special ordinals */
                (v >> 9, v >> 8 & 1 != 0, if o >= 0xf0 { i32::from(o as u8 as i8) } else { o as i32 }, if ifmt == 2 { i64::from(h(e + 4) as i32) } else { 0 })
            }
            _ => {
                let v = u64_at(fx, e).unwrap_or(0);
                let o = (v & 0xffff) as u32;
                ((v >> 32) as u32, v >> 16 & 1 != 0, if o >= 0xfff0 { i32::from(o as u16 as i16) } else { o as i32 }, u64_at(fx, e + 8).unwrap_or(0) as i64)
            }
        };
        let at = u64::from(symbols_off) + u64::from(name_off);
        let name = fx.get(at as usize..).filter(|_| at < size).and_then(|s| s.iter().position(|&c| c == 0).map(|z| &s[..z]))
            .ok_or(c"chained import name outside the fixups")?;
        targets.push((resolve(ord, name, weak), add));
    }
    if !inside(starts_off.into(), 4, size) || starts_off & 3 != 0 { return Err(c"bad chained starts"); }
    let starts = starts_off as usize;
    let nseg = h(starts);
    if !inside(u64::from(starts_off) + 4, u64::from(nseg) * 4, size) { return Err(c"bad chained starts"); }
    for s in 0..nseg as usize {
        let off = h(starts + 4 + s * 4);
        if off == 0 { continue; }
        if !inside(u64::from(starts_off) + u64::from(off), 22, size) || off & 3 != 0 { return Err(c"bad chained segment info"); }
        let si = starts + off as usize;
        let (page_size, fmt, seg_off, npages) = (u16_at(fx, si + 4).unwrap_or(0), u16_at(fx, si + 6).unwrap_or(0), u64_at(fx, si + 8).unwrap_or(0), u16_at(fx, si + 20).unwrap_or(0));
        if !inside(u64::from(starts_off) + u64::from(off) + 22, u64::from(npages) * 2, size) { return Err(c"bad chained page starts"); }
        if fmt != 2 && fmt != 6 { return Err(c"unsupported chained fixups format (arm64e?)"); }
        let seg_base = im.mh_rt.wrapping_add(seg_off); /* segment_offset is relative to the mach header */
        for pg in 0..npages as usize {
            let start = u16_at(fx, si + 22 + pg * 2).unwrap_or(0xffff);
            if start == 0xffff { continue; }
            let mut loc = seg_base.wrapping_add(pg as u64 * u64::from(page_size)).wrapping_add(start.into());
            loop {
                let off = loc.wrapping_sub(im.base);
                if im.mem.len() < 8 || off > (im.mem.len() - 8) as u64 || loc & 3 != 0 { return Err(c"chained fixup outside the image"); }
                let at = off as usize;
                let v = im.get(at);
                let next = v >> 51 & 0xfff;
                if v >> 63 != 0 { /* bind */
                    let (o, add) = ((v & 0xff_ffff) as usize, (v >> 24 & 0xff) as i64);
                    let &(t, addend) = targets.get(o).ok_or(c"chained bind to an unknown import")?;
                    im.put(at, if t != 0 { t.wrapping_add(addend as u64).wrapping_add(add as u64) } else { 0 });
                } else { /* rebase */
                    let (target, high8) = (v & 0xf_ffff_ffff, v >> 36 & 0xff);
                    im.put(at, (if fmt == 6 { im.mh_rt.wrapping_add(target) } else { target.wrapping_add(im.slide as u64) }) | high8 << 56);
                }
                if next == 0 { break; }
                loc = loc.wrapping_add(next * 4);
            }
        }
    }
    Ok(())
}

#[cfg(test)]
#[path = "macho_tests.rs"]
mod tests;
