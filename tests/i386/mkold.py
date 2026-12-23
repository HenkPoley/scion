#!/usr/bin/env python3
"""mkold.py OLD.app: an app whose program is 32-bit Intel only, as the compilers of 2006 made them. Current linkers cannot.
main() calls NSLog(@"scion-old-app: %d calls", 3) and returns 42; a function that nothing provides is there for OLDMAC_CHECK."""
import os, struct, sys
B = 0x2000                                              # where the one segment is loaded; it is at 0x1000 in the file
STUBS, CFSTR, CSTR = B + 0x40, B + 0x80, B + 0xc0
text = b"scion-old-app: %d calls"
le = lambda *v: struct.pack("<%dI" % len(v), *v)
code = b"\x83\xec\x0c"                                  # sub esp, 12
code += b"\xc7\x44\x24\x04" + le(3) + b"\xc7\x04\x24" + le(CFSTR)   # the arguments
code += b"\xe8" + le((STUBS - (B + len(code) + 5)) & 0xffffffff)    # call NSLog
code += b"\xb8" + le(42) + b"\x83\xc4\x0c\xc3"          # mov eax, 42; add esp, 12; ret
seg = bytearray(0x1000)
seg[:len(code)] = code
seg[0x40:0x4a] = b"\xf4" * 10                           # two stubs of 5 bytes, bound by the loader
seg[0x80:0x90] = le(0, 0x7c8, CSTR, len(text))          # a constant NSString
seg[0xc0:0xc0 + len(text)] = text
names = b"\0_main\0_NSLog\0_not_in_scion\0"
at = lambda s: names.index(b"\0" + s + b"\0") + 1
syms = [struct.pack("<IBBhI", at(b"_main"), 0xf, 1, 0, B)] + [struct.pack("<IBBhI", at(s), 1, 0, 0, 0) for s in (b"_NSLog", b"_not_in_scion")]
SYM = 0x2000; IND = SYM + 36; STR = IND + 8
sect = lambda name, sg, addr, size, flags=0, r1=0, r2=0: struct.pack("<16s16s9I", name, sg, addr, size, 0x1000 + addr - B, 2, 0, 0, flags, r1, r2)
sects = sect(b"__text", b"__TEXT", B, 0x40) + sect(b"__jump_table", b"__IMPORT", STUBS, 10, 8, 0, 5) + sect(b"__cfstring", b"__DATA", CFSTR, 16)
cmds = [struct.pack("<II16s8I", 1, 56 + len(sects), b"__TEXT", B, 0x1000, 0x1000, 0x1000, 7, 7, 3, 0) + sects,
        le(2, 24, SYM, len(syms), STR, len(names)), le(11, 80, *[0] * 12, IND, 2, *[0] * 4)]
head = le(0xfeedface, 7, 3, 2, len(cmds), sum(map(len, cmds)), 0) + b"".join(cmds)
macho = head.ljust(0x1000, b"\0") + bytes(seg) + b"".join(syms) + le(1, 2) + names
fat = struct.pack(">7I", 0xcafebabe, 1, 7, 3, 0x1000, len(macho), 12).ljust(0x1000, b"\0") + macho
c = os.path.join(sys.argv[1], "Contents"); os.makedirs(os.path.join(c, "MacOS"), exist_ok=True)
p = os.path.join(c, "MacOS", "Old")
open(p, "wb").write(fat); os.chmod(p, 0o755)
open(os.path.join(c, "Info.plist"), "w").write('<?xml version="1.0" encoding="UTF-8"?>\n<plist version="1.0"><dict><key>CFBundleExecutable</key><string>Old</string>'
    '<key>CFBundleIdentifier</key><string>dev.scion.old</string><key>CFBundleName</key><string>Old</string></dict></plist>\n')
