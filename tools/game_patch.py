"""Create the VR patch for the supported Win10 Steam executable."""

import hashlib
import struct


def align(value, boundary):
    return (value + boundary - 1) & -boundary


class PeLayout:
    def __init__(self, binary):
        self.binary = binary
        self.pe, = struct.unpack_from("<I", binary, 0x3C)
        self.optional = self.pe + 24
        self.sections, = struct.unpack_from("<H", binary, self.pe + 6)
        optional_size, = struct.unpack_from("<H", binary, self.pe + 20)
        self.table = self.optional + optional_size
        self.base, self.section_align, self.file_align = struct.unpack_from("<III", binary, self.optional + 28)
        self.headers, = struct.unpack_from("<I", binary, self.optional + 60)
        self.next_rva, = struct.unpack_from("<I", binary, self.optional + 56)

    def offset(self, address):
        for i in range(self.sections):
            _, _, rva, size, raw = struct.unpack_from("<8sIIII", self.binary, self.table + 40 * i)
            if 0 <= address - rva < size:
                return raw + address - rva
        raise ValueError(f"File offset unavailable for RVA {address:#x}")

    def append_section(self, name, data, characteristics):
        header = self.table + self.sections * 40
        if header + 40 > self.headers or any(self.binary[header:header + 40]):
            raise ValueError("The PE has no free section header")
        rva = self.next_rva
        raw = align(len(self.binary), self.file_align)
        raw_size = align(len(data), self.file_align)
        self.binary.extend(bytes(raw - len(self.binary)))
        self.binary.extend(data)
        self.binary.extend(bytes(raw_size - len(data)))
        struct.pack_into("<8sIIIIIIHHI", self.binary, header, name, len(data), rva, raw_size, raw,
                         0, 0, 0, 0, characteristics)
        self.sections += 1
        self.next_rva = align(rva + len(data), self.section_align)
        struct.pack_into("<H", self.binary, self.pe + 6, self.sections)
        struct.pack_into("<I", self.binary, self.optional + 56, self.next_rva)
        return rva


def add_bridge_imports(pe, names_to_import):
    directory = pe.optional + 104
    old_rva, _ = struct.unpack_from("<II", pe.binary, directory)
    start = pe.offset(old_rva)
    stop = start
    while any(pe.binary[stop:stop + 20]):
        stop += 20
    descriptors = bytes(pe.binary[start:stop])
    rva = pe.next_rva
    imports = bytearray(descriptors + bytes(40))

    def add(data):
        address = rva + len(imports)
        imports.extend(data)
        return address

    dll = add(b"t4k_openxr.dll\0")
    names = []
    for name in names_to_import:
        if len(imports) % 2:
            imports.append(0)
        names.append(add(b"\0\0" + name.encode("ascii") + b"\0"))
    imports.extend(bytes(-len(imports) % 4))
    entries = struct.pack(f"<{len(names) + 1}I", *names, 0)
    lookup = add(entries)
    iat = add(entries)
    struct.pack_into("<IIIII", imports, len(descriptors), lookup, 0, 0, dll, iat)
    pe.append_section(b".t4kimp", imports, 0xC0000040)
    struct.pack_into("<II", pe.binary, directory, rva, len(descriptors) + 40)
    return iat



STEAM_EXE_SHA256 = "591fa01282c4a62eaed8583dac845c369d9330e7e5052e95856b80c8eba2fb1a"


def patch(binary):
    if hashlib.sha256(binary).hexdigest() != STEAM_EXE_SHA256:
        raise ValueError("Expected the supported Win10 Steam executable.")
    pe = PeLayout(binary)

    def write(address, expected, replacement):
        offset = pe.offset(address - pe.base)
        if binary[offset:offset + len(expected)] != expected:
            raise ValueError(f"Unexpected bytes at {address:#x}")
        binary[offset:offset + len(expected)] = replacement

    write_vr_changes(pe, write)


def write_vr_changes(pe, write):
    imports = [
        "_T4kGraphicsFactory@8", "T4kBeginXr", "T4kCopyXr", "T4kXrCamera", "T4kChooseXrSize",
        "T4kConfigureStartup", "T4kXrOverlay", "T4kSetGameplayStep", "_T4kReadGamepad@8",
        "@T4kWindowAudio@12", "T4kShutdownXr", "T4kBeginHudCamera", "T4kEndHudCamera",
        "T4kUseStereoTextProjection", "_T4kStartWithoutDialog@20", "_T4kSkipIntro@24",
    ]
    iat = add_bridge_imports(pe, imports)
    code = bytearray()

    def relative(opcode, target, origin):
        return bytes((opcode,)) + struct.pack("<i", target - origin - 5)

    def here():
        return pe.base + pe.next_rva + len(code)

    def preserve():
        code.extend(bytes.fromhex("9c 60 e8 00 00 00 00"))
        base = here()
        code.extend(b"\x58")
        return base

    def callback(name, base, argument_bytes=8):
        code.extend(bytes.fromhex("ff 90") + struct.pack("<i", pe.base + iat + 4 * imports.index(name) - base))
        code.extend(bytes((0x83, 0xC4, argument_bytes, 0x61, 0x9D)))

    def eye_callback(name, eye):
        base = preserve()
        # The platform renderer owns the swapchain used by the native Present.
        code.extend(bytes.fromhex("8b 88") + struct.pack("<i", 0x543ECC - base))
        code.extend(bytes((0x6A, eye)) + bytes.fromhex("ff b1 80 02 00 00"))
        callback(name, base)

    # SteamVR's compositor shares textures internally, even in the direct
    # OpenXR path. The game's D3D11 device needs a DXGI 1.1 factory in both modes.
    for address in (0x48690D, 0x48EFB7):
        write(address, bytes.fromhex("ff 15 9c 02 4b 00"),
              b"\xff\x15" + struct.pack("<I", pe.base + iat))

    for address, original, name in (
        (0x4913E2, "ff 15 00 02 4b 00", "_T4kStartWithoutDialog@20"),
        (0x490872, "ff 15 a0 01 4b 00", "_T4kSkipIntro@24"),
    ):
        target = pe.base + iat + 4 * imports.index(name)
        write(address, bytes.fromhex(original), b"\xff\x15" + struct.pack("<I", target))
    # Keep the native reader's mappings and edge detection. Its discovery
    # and live poll both read the same combined input stream.
    gamepad = struct.pack("<I", pe.base + iat + 4 * imports.index("_T4kReadGamepad@8"))
    write(0x48D863, bytes.fromhex("8b 3d 84 02 4b 00"), b"\x8b\x3d" + gamepad)
    write(0x48D903, bytes.fromhex("ff 15 84 02 4b 00"), b"\xff\x15" + gamepad)
    # SETFOCUS, KILLFOCUS and the shared ACTIVATE/ACTIVATEAPP branch.
    # The native sound object is in ECX and the callee pops one argument.
    for site in (0x4903FC, 0x49045C, 0x4904CE):
        write(site, relative(0xE8, 0x483C60, site), relative(0xE8, here(), site))
    code.extend(bytes.fromhex("e8 00 00 00 00"))
    base = here()
    code.extend(bytes.fromhex("58 ff a0") + struct.pack("<i", pe.base + iat + 4 * imports.index("@T4kWindowAudio@12") - base))

    # WinMain's normal exit calls platform cleanup here. Release OpenXR
    # on the game thread while the native graphics device is still alive.
    site = 0x491D2B
    write(site, relative(0xE8, 0x490110, site), relative(0xE8, here(), site))
    base = preserve()
    callback("T4kShutdownXr", base, 0)
    code.extend(relative(0xE9, 0x490110, here()))
    # Apply the OpenXR period where the game stores 60 / desktop Hz.
    # The following native instructions use that factor to scale movement and timers.
    timing_site = 0x43C901
    original = bytes.fromhex("f3 0f 11 87 94 00 00 00")
    write(timing_site, original, relative(0xE9, here(), timing_site) + b"\x90" * (len(original) - 5))
    code.extend(original)
    base = preserve()
    code.extend(bytes.fromhex("8d 8f 94 00 00 00 51"))
    callback("T4kSetGameplayStep", base, 4)
    code.extend(relative(0xE9, timing_site + len(original), here()))

    # The native stereo startup skips the desktop postprocess and its
    # shared render history before allocating any of those surfaces.
    startup_site = 0x48F813
    original = bytes.fromhex("c7 86 d4 00 00 00 00 00 00 00")
    write(startup_site, original, relative(0xE9, here(), startup_site) + b"\x90" * (len(original) - 5))
    code.extend(original)
    base = preserve()
    code.extend(bytes.fromhex("8d 90") + struct.pack("<i", 0x543E1A - base) + b"\x52")
    callback("T4kConfigureStartup", base, 4)
    # Leave the original absolute store's relocation intact and bypass it.
    code.extend(relative(0xE9, 0x48F824, here()))

    # The native target builder uses these same sizes for the color buffer,
    # the depth buffer, and the viewport. Keep its window dimensions intact.
    size_site = 0x487EBD
    original = bytes.fromhex("83 be 80 02 00 00 00")
    write(size_site, original, relative(0xE9, here(), size_site) + b"\x90\x90")
    base = preserve()
    code.extend(bytes.fromhex("8d 55 88 52 8d 56 04 52"))
    callback("T4kChooseXrSize", base)
    code.extend(original)
    code.extend(relative(0xE9, size_site + len(original), here()))

    # The event overlay passes an explicit clip-space matrix to the
    # renderer. Replace only that argument and retain native draw state.
    overlay_site = 0x4055AF
    upload = 0x489850
    write(overlay_site, relative(0xE8, upload, overlay_site), relative(0xE8, here(), overlay_site))
    base = preserve()
    code.extend(bytes.fromhex("ff 74 24 28 ff 90"))
    code.extend(struct.pack("<i", pe.base + iat + 4 * imports.index("T4kXrOverlay") - base))
    code.extend(bytes.fromhex("83 c4 04 89 44 24 28 61 9d"))
    code.extend(relative(0xE9, upload, here()))
    # Keep the native effect lists through both eye draws in stereo.
    # These consumers otherwise test a legacy stereo flag the PC build clears.
    for site in (0x45C2D9, 0x45C35F):
        write(site, bytes.fromhex("80 3d 1b 3e 54 00 00"), bytes.fromhex("80 3d 1a 3e 54 00 00"))

    # The menu overlay must draw twice but advance its shared page and
    # event queues only once. Use the flag that controls the two-eye loop.
    write(0x405496, bytes.fromhex("8a 15 1b 3e 54 00"), bytes.fromhex("8a 15 1a 3e 54 00"))

    # Use the native desktop camera basis while retaining the stereo
    # draw loop. The OpenXR pose and frustum are applied after this call.
    site = 0x48D456
    write(site, bytes.fromhex("0f 85 df 00 00 00"), relative(0xE9, 0x48D53B, site) + b"\x90")

    # Vector text applies the desktop aspect factor to clip X in its
    # geometry shader. The OpenXR frustum already projects into eye space.
    site = 0x451903
    original = bytes.fromhex("f3 0f 11 80 28 2c 00 00")
    write(site, original, relative(0xE9, here(), site) + b"\x90" * (len(original) - 5))
    code.extend(original)
    base = preserve()
    code.extend(bytes.fromhex("ff 74 24 1c"))  # Saved EAX is the native renderer.
    callback("T4kUseStereoTextProjection", base, 4)
    code.extend(relative(0xE9, site + len(original), here()))

    site = 0x4408A6
    draw_score = 0x440DE0
    write(site, relative(0xE8, draw_score, site), relative(0xE9, here(), site))
    base = preserve()
    code.extend(bytes.fromhex("53 56"))  # EBX is the eye index and ESI is the renderer.
    callback("T4kBeginHudCamera", base)
    code.extend(relative(0xE8, draw_score, here()))
    base = preserve()
    callback("T4kEndHudCamera", base, 0)
    code.extend(relative(0xE9, site + 5, here()))

    draw = 0x43F0D0
    for eye, site in enumerate((0x4915EF, 0x491600)):
        write(site, relative(0xE8, draw, site), relative(0xE9, here(), site))
        if eye == 0:
            base = preserve()
            code.extend(bytes.fromhex("8d 90") + struct.pack("<i", 0x543E1A - base))
            code.extend(bytes.fromhex("8b 88") + struct.pack("<i", 0x543ECC - base))
            # From renderer + 0x2A34 the native stereo path sets bytes 0 and 2.
            code.extend(b"\xff\xb0" + struct.pack("<i", 0x543EC0 - base))
            code.extend(bytes.fromhex("8d 99 34 2a 00 00 53 52 ff b1 80 02 00 00"))
            callback("T4kBeginXr", base, 16)
        code.extend(relative(0xE8, draw, here()))
        eye_callback("T4kCopyXr", eye)
        code.extend(relative(0xE9, site + 5, here()))

    camera = 0x48D080
    for site in (0x43F4E0, 0x441761):
        write(site, relative(0xE8, camera, site), relative(0xE8, here(), site))
        # Copy the native camera arguments so it can clean its own stack.
        code.extend(bytes.fromhex("55 8b ec ff 75 14 ff 75 10 ff 75 0c ff 75 08"))
        code.extend(relative(0xE8, camera, here()))
        base = preserve()
        code.extend(bytes.fromhex("ff 75 14 ff 75 0c ff 75 08"))
        callback("T4kXrCamera", base, 12)
        code.extend(bytes.fromhex("5d c2 10 00"))

    pe.append_section(b".t4kvr", code, 0x60000020)
