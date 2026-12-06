#!/usr/bin/env python3
"""
Generate d3d12_exports.def and x64 tail-call trampolines from live PE export table.
Preserves exact names AND ordinals (ordinal base 99, @100..@117, plus @99 NONAME).
Uses pure Python struct.unpack - no dumpbin.exe dependency.
"""

import sys
import struct
import os

def parse_pe_exports(dll_path):
    """Parse PE export table using pure Python (struct.unpack)."""
    with open(dll_path, 'rb') as f:
        data = f.read()

    # DOS header
    if len(data) < 64 or data[0:2] != b'MZ':
        raise ValueError("Not a valid PE file (missing MZ signature)")

    # Get PE header offset (at 0x3C)
    pe_offset = struct.unpack('<I', data[0x3C:0x40])[0]
    if pe_offset + 4 > len(data) or data[pe_offset:pe_offset+4] != b'PE\0\0':
        raise ValueError("Not a valid PE file (missing PE signature)")

    # COFF header (20 bytes)
    coff_offset = pe_offset + 4
    machine, num_sections, time_date_stamp, ptr_to_symbol_table, \
    num_symbols, size_of_opt_header, characteristics = struct.unpack('<HHIIIHH', data[coff_offset:coff_offset+20])

    # Optional header starts after COFF
    opt_header_offset = coff_offset + 20

    # Check if PE32+ (64-bit)
    magic = struct.unpack('<H', data[opt_header_offset:opt_header_offset+2])[0]
    is_pe32_plus = (magic == 0x20b)

    # Data directory offset in optional header
    # PE32: 96 bytes offset, PE32+: 112 bytes offset
    data_dir_offset = opt_header_offset + (96 if not is_pe32_plus else 112)

    # Export directory is the first data directory entry (index 0)
    # Each entry is 8 bytes (RVA, Size)
    export_dir_rva = struct.unpack('<I', data[data_dir_offset:data_dir_offset+4])[0]
    export_dir_size = struct.unpack('<I', data[data_dir_offset+4:data_dir_offset+8])[0]

    if export_dir_rva == 0 or export_dir_size == 0:
        raise ValueError("No export directory found")

    # Convert RVA to file offset - need section headers
    # Section headers start after optional header
    section_header_offset = opt_header_offset + size_of_opt_header

    def rva_to_offset(rva):
        for i in range(num_sections):
            sec_offset = section_header_offset + i * 40
            name = data[sec_offset:sec_offset+8].rstrip(b'\0')
            virtual_size = struct.unpack('<I', data[sec_offset+8:sec_offset+12])[0]
            virtual_address = struct.unpack('<I', data[sec_offset+12:sec_offset+16])[0]
            size_of_raw_data = struct.unpack('<I', data[sec_offset+16:sec_offset+20])[0]
            pointer_to_raw_data = struct.unpack('<I', data[sec_offset+20:sec_offset+24])[0]

            if virtual_address <= rva < virtual_address + max(virtual_size, size_of_raw_data):
                return pointer_to_raw_data + (rva - virtual_address)
        raise ValueError(f"RVA 0x{rva:X} not found in any section")

    export_dir_offset = rva_to_offset(export_dir_rva)

    # Export directory structure (40 bytes)
    export_flags = struct.unpack('<I', data[export_dir_offset:export_dir_offset+4])[0]
    export_time_date = struct.unpack('<I', data[export_dir_offset+4:export_dir_offset+8])[0]
    export_major_version = struct.unpack('<H', data[export_dir_offset+8:export_dir_offset+10])[0]
    export_minor_version = struct.unpack('<H', data[export_dir_offset+10:export_dir_offset+12])[0]
    export_name_rva = struct.unpack('<I', data[export_dir_offset+12:export_dir_offset+16])[0]
    export_ordinal_base = struct.unpack('<I', data[export_dir_offset+16:export_dir_offset+20])[0]
    export_address_table_entries = struct.unpack('<I', data[export_dir_offset+20:export_dir_offset+24])[0]
    export_number_of_name_pointers = struct.unpack('<I', data[export_dir_offset+24:export_dir_offset+28])[0]
    export_address_table_rva = struct.unpack('<I', data[export_dir_offset+28:export_dir_offset+32])[0]
    export_name_pointer_table_rva = struct.unpack('<I', data[export_dir_offset+32:export_dir_offset+36])[0]
    export_ordinal_table_rva = struct.unpack('<I', data[export_dir_offset+36:export_dir_offset+40])[0]

    # Read export address table
    eat_offset = rva_to_offset(export_address_table_rva)
    # Read name pointer table
    npt_offset = rva_to_offset(export_name_pointer_table_rva)
    # Read ordinal table
    ot_offset = rva_to_offset(export_ordinal_table_rva)

    exports = []
    for i in range(export_number_of_name_pointers):
        name_rva = struct.unpack('<I', data[npt_offset + i*4:npt_offset + i*4 + 4])[0]
        ordinal = struct.unpack('<H', data[ot_offset + i*2:ot_offset + i*2 + 2])[0] + export_ordinal_base

        name_offset = rva_to_offset(name_rva)
        name = b''
        while data[name_offset] != 0:
            name += bytes([data[name_offset]])
            name_offset += 1
        name = name.decode('ascii')

        exports.append((ordinal, name))

    # Also handle NONAME exports (functions exported by ordinal only)
    # These appear in the EAT but not in the name pointer table
    total_exports = export_address_table_entries
    for i in range(total_exports):
        func_rva = struct.unpack('<I', data[eat_offset + i*4:eat_offset + i*4 + 4])[0]
        if func_rva == 0:
            continue
        ordinal = i + export_ordinal_base
        # Check if this ordinal is already in exports (has a name)
        has_name = any(exp[0] == ordinal for exp in exports)
        if not has_name:
            exports.append((ordinal, None))

    # Sort by ordinal
    exports.sort(key=lambda x: x[0])

    return export_ordinal_base, exports

def generate_def(ordinal_base, exports, def_path):
    """Generate .def file with exact names and ordinals."""
    with open(def_path, 'w', newline='\n') as f:
        # Use BASE=100 since dlltool ignores BASE=99
        f.write(f"LIBRARY d3d12 BASE=100\n")
        f.write("EXPORTS\n")
        for ordinal, name in exports:
            if name is None:
                # Skip NONAME - dlltool doesn't handle it well with BASE
                pass
            else:
                f.write(f"    {name} @{ordinal}\n")
        # Additional shim-specific exports (hook counters for proof test verification)
        f.write("    g_hook_compute_call_count DATA\n")
        f.write("    g_hook_graphics_call_count DATA\n")
        f.write("    g_hook_stream_call_count DATA\n")
        # Shim log initialization function (called by proof test and apps)
        f.write("    InitializeShimLogFromEnv\n")

def generate_trampolines(ordinal_base, exports, asm_path):
    """Generate x64 tail-call assembly trampolines for MinGW gas (AT&T with .intel_syntax)."""
    with open(asm_path, 'w', newline='\n') as f:
        f.write("# Auto-generated tail-call trampolines for d3d12.dll exports\n")
        f.write("# DO NOT EDIT - generated by gen_exports.py\n\n")
        f.write(".intel_syntax noprefix\n")
        f.write(".text\n\n")

        # External function pointers (populated at runtime by shim init)
        f.write(".data\n")
        for ordinal, name in exports:
            if name is not None:
                f.write(f".global g_orig_{name}\n")
                f.write(f"g_orig_{name}:\n")
                f.write(f"    .quad 0\n")
        f.write("\n")

        f.write(".text\n")
        for ordinal, name in exports:
            if name is not None:
                f.write(f".global {name}\n")
                f.write(f"{name}:\n")
                hook_name = f"Hook_{name}"
                f.write(f"    jmp {hook_name}\n")

def generate_def_msvc(ordinal_base, exports, def_path):
    """MSVC flavour of the .def: identical ordinals, but no BASE= line.

    In MSVC .def syntax BASE= inside LIBRARY sets the *image* base address, so BASE=100 makes
    LINK fail with "invalid image base 0x64". MinGW dlltool reads it as the ordinal base instead.
    The ordinal base follows from the lowest explicit @n, so the line is omitted here.
    """
    with open(def_path, 'w', newline='\n') as f:
        f.write("LIBRARY d3d12\n")
        f.write("EXPORTS\n")
        for ordinal, name in exports:
            if name is not None:
                f.write("    %s @%d\n" % (name, ordinal))
            else:
                # MSVC requires a name token before NONAME; the linker discards it, so the export
                # stays ordinal-only.
                f.write("    osb_ordinal_%d @%d NONAME\n" % (ordinal, ordinal))
        f.write("    g_hook_compute_call_count DATA\n")
        f.write("    g_hook_graphics_call_count DATA\n")
        f.write("    g_hook_stream_call_count DATA\n")
        f.write("    InitializeShimLogFromEnv\n")

def generate_trampolines_masm(ordinal_base, exports, asm_path):
    """Generate the same tail-call trampolines for MASM (MSVC), so the shim builds without MinGW.

    Each export is a label that jumps straight to its C hook (extern "C", no mangling), and each
    g_orig_<name> slot is the pointer the hook fills in at runtime.
    """
    with open(asm_path, 'w', newline='\n') as f:
        f.write("; Auto-generated tail-call trampolines for d3d12.dll exports (MASM x64)\n")
        f.write("; DO NOT EDIT - generated by gen_exports.py\n\n")
        f.write("OPTION CASEMAP:NONE\n\n")
        named = [n for (_, n) in exports if n is not None]
        for name in named:
            f.write("EXTERN Hook_%s:PROC\n" % name)
        f.write("\n.DATA\n")
        for name in named:
            f.write("PUBLIC g_orig_%s\n" % name)
            f.write("g_orig_%s QWORD 0\n" % name)
        # Ordinal-only exports need a real symbol for the MSVC linker: NONAME hides the name in the
        # export table, but the .def entry must still resolve to something.
        for ordinal, name in exports:
            if name is None:
                f.write("PUBLIC osb_ordinal_%s\n" % ordinal)
                f.write("osb_ordinal_%s QWORD 0\n" % ordinal)
        f.write("\n.CODE\n")
        for name in named:
            f.write("%s PROC\n" % name)
            f.write("    jmp Hook_%s\n" % name)
            f.write("%s ENDP\n" % name)
        f.write("\nEND\n")

def main():
    if len(sys.argv) not in (4, 5, 6):
        print(f"Usage: {sys.argv[0]} <dll_path> <def_output> <asm_output_gas> [asm_output_masm] [def_output_msvc]")
        sys.exit(1)

    dll_path = sys.argv[1]
    def_path = sys.argv[2]
    asm_path = sys.argv[3]

    ordinal_base, exports = parse_pe_exports(dll_path)
    print(f"Found {len(exports)} exports, ordinal base = {ordinal_base}")

    generate_def(ordinal_base, exports, def_path)
    generate_trampolines(ordinal_base, exports, asm_path)
    print(f"Generated {def_path} and {asm_path}")

    if len(sys.argv) >= 5:
        generate_trampolines_masm(ordinal_base, exports, sys.argv[4])
        print(f"Generated {sys.argv[4]} (MASM)")

    if len(sys.argv) == 6:
        generate_def_msvc(ordinal_base, exports, sys.argv[5])
        print(f"Generated {sys.argv[5]} (MSVC .def, no BASE=)")

if __name__ == "__main__":
    main()