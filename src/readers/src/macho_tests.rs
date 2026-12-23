use super::*;

fn le32(v: &mut Vec<u8>, x: u32) { v.extend_from_slice(&x.to_le_bytes()); }
fn le64(v: &mut Vec<u8>, x: u64) { v.extend_from_slice(&x.to_le_bytes()); }
fn name16(v: &mut Vec<u8>, s: &str) { let mut b = [0u8; 16]; b[..s.len()].copy_from_slice(s.as_bytes()); v.extend_from_slice(&b); }

/// a thin image: a header, then `cmds` (each already padded)
fn macho(cpu: u32, cmds: &[Vec<u8>]) -> Vec<u8> {
    let mut v = Vec::new();
    le32(&mut v, MH_MAGIC_64); le32(&mut v, cpu); le32(&mut v, 3); le32(&mut v, 2);
    le32(&mut v, cmds.len() as u32); le32(&mut v, cmds.iter().map(|c| c.len() as u32).sum()); le32(&mut v, 0); le32(&mut v, 0);
    for c in cmds { v.extend_from_slice(c); }
    v.resize(v.len().max(0x1000), 0);
    v
}
fn segment(name: &str, vmaddr: u64, vmsize: u64, fileoff: u64, filesize: u64, prot: u32) -> Vec<u8> {
    let mut v = Vec::new();
    le32(&mut v, LC_SEGMENT_64); le32(&mut v, SEG_SIZE as u32); name16(&mut v, name);
    le64(&mut v, vmaddr); le64(&mut v, vmsize); le64(&mut v, fileoff); le64(&mut v, filesize);
    le32(&mut v, prot); le32(&mut v, prot); le32(&mut v, 0); le32(&mut v, 0);
    v
}
fn lc_str(cmd: u32, at: u32, s: &str) -> Vec<u8> {
    let mut v = Vec::new();
    le32(&mut v, cmd); le32(&mut v, 0); le32(&mut v, at);
    v.resize(at as usize, 0);
    v.extend_from_slice(s.as_bytes()); v.push(0);
    while v.len() % 8 != 0 { v.push(0); }
    let n = v.len() as u32; v[4..8].copy_from_slice(&n.to_le_bytes());
    v
}

#[test]
fn slices() {
    let x = macho(CPU_X86_64, &[segment("__TEXT", 0x1000, 0x1000, 0, 0x1000, 5)]);
    assert_eq!(pick_slice(&x, 0), Some((0, x.len())));
    assert_eq!(pick_slice(&x, CPU_ARM64), None);
    assert_eq!(pick_slice(&x[..20], 0), None);
    let a = macho(CPU_ARM64, &[segment("__TEXT", 0x1000, 0x1000, 0, 0x1000, 5)]);
    let mut fat = vec![0xca, 0xfe, 0xba, 0xbe, 0, 0, 0, 2];
    for (cpu, off, len) in [(CPU_ARM64, 0x1000u32, a.len() as u32), (CPU_X86_64, 0x3000, x.len() as u32)] {
        for w in [cpu, 0, off, len, 12] { fat.extend_from_slice(&w.to_be_bytes()); }
    }
    fat.resize(0x1000, 0); fat.extend_from_slice(&a); fat.resize(0x3000, 0); fat.extend_from_slice(&x);
    assert_eq!(pick_slice(&fat, 0), Some((0x3000, x.len())));
    assert_eq!(pick_slice(&fat, CPU_ARM64), Some((0x1000, a.len())));
    fat.truncate(0x3000 + 100); /* the x86_64 slice runs past the end: arm64 is the fallback */
    assert_eq!(pick_slice(&fat, 0), Some((0x1000, a.len())));
}

#[test]
fn old_intel() {
    let fat = |cpus: &[u32]| {
        let mut f = vec![0xca, 0xfe, 0xba, 0xbe, 0, 0, 0, cpus.len() as u8];
        for c in cpus { for w in [*c, 0, 0x1000, 0x1000, 12] { f.extend_from_slice(&w.to_be_bytes()); } }
        f
    };
    assert!(only_i386(&fat(&[18, CPU_I386])));
    assert!(!only_i386(&fat(&[CPU_I386, CPU_X86_64])));
    assert!(!only_i386(&fat(&[18])));
    let mut cut = fat(&[18, CPU_I386]); cut.truncate(30); assert!(!only_i386(&cut));
    cut[4] = 0xff; assert!(!only_i386(&cut)); assert!(!only_i386(&[]));
    assert!(only_i386(&[0xce, 0xfa, 0xed, 0xfe, 7, 0, 0, 0]));
    assert!(!only_i386(&macho(CPU_X86_64, &[])));
}

#[test]
fn load_commands() {
    let m = macho(CPU_ARM64, &[segment("__PAGEZERO", 0, 0x1_0000_0000, 0, 0, 0), segment("__TEXT", 0x1_0000_0000, 0x4000, 0, 0x1000, 5),
                               lc_str(LC_LOAD_DYLIB, 24, "/usr/lib/libSystem.B.dylib"), lc_str(LC_LOAD_WEAK_DYLIB, 24, "@rpath/W.dylib"),
                               lc_str(LC_RPATH, 12, "@loader_path")]);
    let mut seen = Vec::new();
    let l = commands(&m, |c| seen.push(c)).unwrap();
    assert_eq!(l, Layout { lo: 0x1_0000_0000, hi: 0x1_0000_4000, arm: true });
    assert_eq!(seen.len(), 5);
    let Cmd::Dylib { name, weak: false, reexport: false } = seen[2] else { panic!("{:?}", seen[2]) };
    assert!(m[name..].starts_with(b"/usr/lib/libSystem.B.dylib\0"));
    assert!(matches!(seen[3], Cmd::Dylib { weak: true, .. }));
    /* a name offset past its command, a command size that is not a multiple of 8, no segments */
    let mut bad = lc_str(LC_RPATH, 12, "x"); bad[8] = 200;
    assert_eq!(commands(&macho(CPU_X86_64, &[segment("__TEXT", 0x1000, 0x1000, 0, 0x1000, 5), bad]), |_| {}), Err(c"bad rpath"));
    let mut odd = segment("__TEXT", 0x1000, 0x1000, 0, 0x1000, 5); odd[4] = 71;
    assert_eq!(commands(&macho(CPU_X86_64, &[odd]), |_| {}), Err(c"bad load command size"));
    assert_eq!(commands(&macho(CPU_X86_64, &[lc_str(LC_RPATH, 12, "x")]), |_| {}), Err(c"no segments"));
    assert_eq!(commands(&macho(CPU_X86_64, &[segment("__TEXT", 0x1000, 0x1000, 0xff000, 0x1000, 5)]), |_| {}), Err(c"bad segment range"));
}

#[test]
fn export_trie() {
    /* root: no terminal, 1 child "_" -> node 5: no terminal, 2 children "a" -> 13, "b" -> 17 */
    let t = [0, 1, b'_', 0, 5, 0, 2, b'a', 0, 13, b'b', 0, 17, 2, 0, 0x10, 0, 3, 8, 2, 0, 0];
    let mut got = Vec::new();
    assert!(exports(&t, |e| got.push(format!("{e:?}"))));
    assert_eq!(got.len(), 2);
    assert!(got.contains(&format!("{:?}", Export::Symbol { name: b"_a", value: 0x10, absolute: false })));
    assert!(got.contains(&format!("{:?}", Export::Reexport { name: b"_b", ordinal: 2, import: b"" })));
    /* a child that points back at the root: refused, not followed forever */
    let lp = [0, 1, b'x', 0, 0];
    assert!(!exports(&lp, |_| {}));
    assert!(!exports(&[], |_| {}));
}

fn image(mem: &mut [u8]) -> Image<'_> {
    let base = mem.as_ptr() as u64;
    Image { mem, base, slide: base as i64 - 0x1000, mh_rt: base, segs: vec![0x1000] }
}

#[test]
fn rebase_and_bind() {
    let mut mem = [0u8; 64];
    mem[8..16].copy_from_slice(&0x1010u64.to_le_bytes());
    let mut im = image(&mut mem);
    let slide = im.slide;
    /* segment 0 + 8, rebase 1; then a slot past the end */
    rebase(&mut im, &[0x20, 8, 0x51, 0]).unwrap();
    assert_eq!(im.get(8), 0x1010u64.wrapping_add(slide as u64));
    assert_eq!(rebase(&mut im, &[0x20, 60, 0x51]), Err(c"rebase outside the image"));
    assert_eq!(rebase(&mut im, &[0x20, 0x80]), Err(c"truncated rebase info"));
    /* ordinal 1, "_f", segment 0 + 16, bind; ordinal 1, "_g", addend 4, bind at 24 */
    let ops = [0x11, 0x40, b'_', b'f', 0, 0x70, 16, 0x90, 0x40, b'_', b'g', 0, 0x60, 4, 0x90, 0];
    let mut calls = Vec::new();
    bind(&mut im, &ops, false, &mut |o, n, w| { calls.push((o, n.to_vec(), w)); 0x5000 }).unwrap();
    assert_eq!(calls, vec![(1, b"_f".to_vec(), false), (1, b"_g".to_vec(), false)]);
    assert_eq!((im.get(16), im.get(24)), (0x5000, 0x5004));
    assert_eq!(bind(&mut im, &[0x40, b'x'], false, &mut |_, _, _| 0), Err(c"truncated bind info"));
    assert_eq!(bind(&mut im, &[0x7f, 0], false, &mut |_, _, _| 0), Err(c"bad segment index"));
}

#[test]
fn chained_fixups() {
    /* header (28 bytes), starts at 28: 1 segment info at +8, imports at 64 (format 1), symbols at 72 */
    let mut fx = Vec::new();
    for w in [0u32, 28, 64, 72, 1, 1, 0] { le32(&mut fx, w); }
    le32(&mut fx, 1); le32(&mut fx, 8);                       /* starts: 1 segment, info at +8 */
    le32(&mut fx, 24); fx.extend_from_slice(&0x1000u16.to_le_bytes()); fx.extend_from_slice(&6u16.to_le_bytes());
    le64(&mut fx, 0); le32(&mut fx, 0); fx.extend_from_slice(&1u16.to_le_bytes()); fx.extend_from_slice(&0u16.to_le_bytes());
    fx.resize(64, 0);
    le32(&mut fx, 1 << 9 | 1);                                /* import 0: ordinal 1, name at 1 */
    fx.resize(72, 0);
    fx.extend_from_slice(b"\0_f\0");
    let mut mem = [0u8; 32];
    mem[0..8].copy_from_slice(&(1u64 << 63 | 2 << 51).to_le_bytes());   /* bind import 0, next 8 bytes on */
    mem[8..16].copy_from_slice(&0x20u64.to_le_bytes());                 /* rebase to mh + 0x20, last */
    let mut im = image(&mut mem);
    let mh = im.mh_rt;
    let mut names = Vec::new();
    chained(&mut im, &fx, &mut |o, n, _| { names.push((o, n.to_vec())); 0x7000 }).unwrap();
    assert_eq!(names, vec![(1, b"_f".to_vec())]);
    assert_eq!((im.get(0), im.get(8)), (0x7000, mh + 0x20));
    /* a chain that leaves the image */
    let mut mem = [0u8; 32];
    mem[0..8].copy_from_slice(&(100u64 << 51).to_le_bytes());
    let mut im = image(&mut mem);
    assert_eq!(chained(&mut im, &fx, &mut |_, _, _| 1), Err(c"chained fixup outside the image"));
    assert_eq!(chained(&mut im, &fx[..20], &mut |_, _, _| 1), Err(c"truncated chained fixups header"));
}
