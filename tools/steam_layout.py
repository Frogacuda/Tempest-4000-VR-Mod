"""Build the v1.0.1 patch using layout metadata for Steam build 3286015."""

import struct

from game_patch import PeLayout, write_vr_changes


PATCHED_SHA256 = "0f42fc5b7b98770d2700bc90d7c5a66b5f1155ad69e8183263b843ee95aefe2e"
PATCH_RESOURCE_SHA256 = "ec2f1bffd38c0c9d72f02b686f4976382447562856c34efa645f5131e73e7261"


def patch_buffers():
    # Only the PE fields used by PeLayout and the original bytes at edited sites
    # participate in the delta. All other bytes cancel when the buffers are diffed.
    before = bytearray(0x1AA200)
    pe_offset, optional_size = 0x128, 0xE0
    optional = pe_offset + 24
    table = optional + optional_size
    # Virtual address, on-disk size and file offset of each original section.
    sections = [
        (0x001000, 0xAE600, 0x000400), (0x0B0000, 0x25C00, 0x0AEA00),
        (0x0D6000, 0x67C00, 0x0D4600), (0x15C000, 0x64E00, 0x13C200),
        (0x1C1000, 0x09200, 0x1A1000),
    ]
    struct.pack_into("<I", before, 0x3C, pe_offset)
    struct.pack_into("<H", before, pe_offset + 6, len(sections))
    struct.pack_into("<H", before, pe_offset + 20, optional_size)
    struct.pack_into("<III", before, optional + 28, 0x400000, 0x1000, 0x200)
    struct.pack_into("<II", before, optional + 56, 0x1CB000, 0x400)
    for i, section in enumerate(sections):
        struct.pack_into("<III", before, table + 40 * i + 12, *section)

    # Import lookup, library-name and address-table RVAs from the supported PE.
    # The bridge import is appended to this table by the normal patch generator.
    imports = [
        (0xD4BF8, 0xD4C9C, 0xB0284), (0xD4C10, 0xD4CBE, 0xB029C),
        (0xD4C00, 0xD4CDC, 0xB028C), (0xD4974, 0xD4D04, 0xB0000),
        (0xD4BE8, 0xD4D26, 0xB0274), (0xD4990, 0xD4FA4, 0xB001C),
        (0xD4B24, 0xD52CE, 0xB01B0), (0xD4980, 0xD530E, 0xB000C),
        (0xD4B1C, 0xD5330, 0xB01A8), (0xD4C50, 0xD5376, 0xB02DC),
        (0xD4C60, 0xD54FE, 0xB02EC), (0xD4BF0, 0xD550C, 0xB027C),
        (0xD4B14, 0xD5532, 0xB01A0), (0xD4C08, 0xD555C, 0xB0294),
        (0xD4C18, 0xD5666, 0xB02A4),
    ]
    directory = 0xD4834
    struct.pack_into("<II", before, optional + 104, directory, 0x140)
    start = PeLayout(before).offset(directory)
    for i, (lookup, name, address) in enumerate(imports):
        struct.pack_into("<IIIII", before, start + 20 * i, lookup, 0, 0, name, address)

    after = bytearray(before)
    pe = PeLayout(after)

    def write(address, expected, replacement):
        offset = pe.offset(address - pe.base)
        before[offset:offset + len(expected)] = expected
        after[offset:offset + len(expected)] = replacement

    write_vr_changes(pe, write)
    return before, after
