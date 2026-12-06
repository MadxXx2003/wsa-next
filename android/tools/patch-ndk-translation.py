#!/usr/bin/env python3
# WSA-Next © 2026 Marek Wesołowski - wesmar
# Patches Google's ARM64 translator (vendor/ndk_translation/system/lib64/libndk_translation.so,
# berberis from the Android 16 emulator image x86_64-36_r07, see fetch_gms.sh step 4) in place so
# that translated code opening the host linker gets its own ARM64 linker (#67).
#
# In a translated process AT_BASE points at the ARM64 linker (/system/bin/arm64/linker64), and
# that linker calls itself "/system/bin/linker64" in dl_iterate_phdr, as on a phone. Hooking
# libraries take the ELF header from memory and the section headers and .symtab from the file
# /system/bin/linker64, which is the x86_64 linker here: the offsets do not match, ByteHook's init
# fails with 3 (BYTEHOOK_STATUS_CODE_INITERR_SYM) and Blue Archive exits with System.exit(1). The
# translator already gives translated code its own /proc/cpuinfo in the same place.
#
# berberis::OpenatForGuest picks the path it passes to openat() with "test rax, rax / cmovne r12,
# rax" (rax: a path the translator substitutes, or 0; r12: the guest's path). Those 7 bytes become
# a jump to code appended after .plt, in the zero padding before the next segment, and the
# executable LOAD segment grows over it:
#
#     test rax, rax ; jne translated
#     sub rsp, 0x130 ; stat(r12, rsp) ; stat("/system/bin/linker64", rsp + 0x90)
#     both succeeded and st_dev, st_ino equal: r12 = "/system/bin/arm64/linker64"
#     add rsp, 0x130 ; jmp back
#   translated: mov r12, rax ; jmp back
#
# Any name of the host linker's file matches (the /apex path, the symlink). stat() keeps invalid
# guest pointers harmless (EFAULT), as the translator's own /proc/cpuinfo check does; only
# callee-saved registers are live at that point.
#
# Usage: patch-ndk-translation.py <libndk_translation.so>
#   the original translator is patched, a patched one is left as it is, anything else is an error
import hashlib
import struct
import sys

ORIGINAL = "fbadc774c989534a"   # SHA-256 prefix of x86_64-36_r07's libndk_translation.so
PATCHED = "72428dccf2d5be15"    # the same file with this patch
SITE = 0x4433AA                 # test rax,rax / cmovne r12,rax in OpenatForGuest
SITE_BYTES = bytes.fromhex("4885c04c0f45e0")
CAVE = 0x45FF00                 # after .plt; the executable segment ends at 0x45fe70
SEGMENT_VADDR, SEGMENT_SIZE = 0x134000, 0x32BE70
SEGMENT_LIMIT = 0x460000        # the next LOAD segment
# Linked at CAVE: stat@plt 0x45f580, back to 0x4433b1, then the two paths.
CAVE_CODE = bytes.fromhex(
    "4885c0755e4881ec300100004c89e74889e6e869f6ffff85c0753c488d3d49000000488db42490000000e851f6"
    "ffff85c07524488b0424483b8424900000007516488b442408483b84249800000075074c8d25290000004881c4"
    "30010000e94e34feff4989c4e94634feff2f73797374656d2f62696e2f6c696e6b65723634002f73797374656d"
    "2f62696e2f61726d36342f6c696e6b6572363400")


def rel32(at, target):
    return struct.pack("<i", target - (at + 5))


def patch(data):
    if data[SITE:SITE + len(SITE_BYTES)] != SITE_BYTES:
        sys.exit("unexpected code at the OpenatForGuest site")
    if data[CAVE:CAVE + len(CAVE_CODE)] != bytes(len(CAVE_CODE)) or CAVE + len(CAVE_CODE) > SEGMENT_LIMIT:
        sys.exit("no free padding for the cave after the executable segment")
    data[CAVE:CAVE + len(CAVE_CODE)] = CAVE_CODE
    data[SITE:SITE + len(SITE_BYTES)] = b"\xe9" + rel32(SITE, CAVE) + b"\x90\x90"
    phoff = struct.unpack_from("<Q", data, 0x20)[0]
    phentsize, phnum = struct.unpack_from("<HH", data, 0x36)
    for i in range(phnum):
        off = phoff + i * phentsize
        p_type, p_flags = struct.unpack_from("<II", data, off)
        p_vaddr = struct.unpack_from("<Q", data, off + 0x10)[0]
        p_filesz, p_memsz = struct.unpack_from("<QQ", data, off + 0x20)
        if p_type == 1 and p_flags == 5 and p_vaddr == SEGMENT_VADDR:
            if p_filesz != SEGMENT_SIZE or p_memsz != SEGMENT_SIZE:
                sys.exit("unexpected executable segment size")
            size = CAVE + len(CAVE_CODE) - SEGMENT_VADDR
            struct.pack_into("<QQ", data, off + 0x20, size, size)
            return
    sys.exit("executable LOAD segment not found")


def main(path):
    data = bytearray(open(path, "rb").read())
    digest = hashlib.sha256(data).hexdigest()
    if digest.startswith(PATCHED):
        print(f"{path}: patched already")
        return
    if not digest.startswith(ORIGINAL):
        sys.exit(f"{path}: SHA-256 {digest[:16]} is not the translator this patch was made for; "
                 "the new build needs the patch worked out again")
    patch(data)
    digest = hashlib.sha256(data).hexdigest()
    if not digest.startswith(PATCHED):
        sys.exit(f"{path}: patched file has SHA-256 {digest[:16]}, expected {PATCHED}")
    open(path, "wb").write(data)
    print(f"{path}: guest opens of the host linker get the ARM64 linker (#67)")


if __name__ == "__main__":
    if len(sys.argv) != 2:
        sys.exit("usage: patch-ndk-translation.py <libndk_translation.so>")
    main(sys.argv[1])
