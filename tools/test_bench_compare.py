#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
"""bench_compare.py and link_map.py on synthetic layout families and a fake driver."""

import collections
import contextlib
import csv
import io
import os
from pathlib import Path
import struct
import tempfile
import unittest

import bench_compare
import link_map
import wide_size_table

PADS = (0, 480, 720, 816, 1136, 1424, 1696, 1856)
CODE, DATA = 0x6, 0x2  # SHF_ALLOC | SHF_EXECINSTR, SHF_ALLOC
DRIVER = [(".text.unlikely", CODE, 0x40), (".text.startup", CODE, 0x200), (".text", CODE, 0x100),
          (".text._Z3foov", CODE, 0x30), (".rodata", DATA, 0x20)]
LIBRARY = {"pffft.c.o": [(".text", CODE, 0x400), (".rodata", DATA, 0x40)],
           "pffft_common.c.o": [(".text", CODE, 0x90)]}
CRT = "crt/Scrt1.o"
PROPERTY = bytes.fromhex("040000001000000005000000474e5500020000c0040000000300000000000000")  # IBT, SHSTK


# Minimal ELF and ar writers (64-bit little endian).

def elf(sections, symbols=()):
    """bytes of an ELF file with these (name, flags, address, size[, contents[, group]]) sections
    and symbols; sections without contents have none in the file, and a section with a group
    signature is put in a COMDAT group of that name."""
    signatures = list(dict.fromkeys(sec[5] for sec in sections if len(sec) > 5 and sec[5] is not None))
    symbols = list(symbols) + [(name, 0) for name in signatures]
    names = b"\0" + b"".join(n.encode() + b"\0" for n in [sec[0] for sec in sections]
                             + [".group", ".symtab", ".strtab", ".shstrtab"])
    strings = b"\0" + b"".join(n.encode() + b"\0" for n, _ in symbols)
    table = b"\0" * 24
    position = 1
    for name, value in symbols:
        table += struct.pack("<I2BH2Q", position, 0x12, 0, 1, value, 0)
        position += len(name) + 1
    body = 64
    offsets = {"shstrtab": body, "strtab": body + len(names), "symtab": body + len(names) + len(strings)}
    groups = {name: [i + 1 for i, sec in enumerate(sections) if len(sec) > 5 and sec[5] is not None
                     and sec[5] == name]
              for name in signatures}
    contents = b""
    placed = []
    for section in sections:
        data = section[4] if len(section) > 4 else None
        placed.append(None if data is None else offsets["symtab"] + len(table) + len(contents))
        contents += data or b""
    group_at = {}
    for name, members in groups.items():
        group_at[name] = offsets["symtab"] + len(table) + len(contents)
        contents += struct.pack(f"<{len(members) + 1}I", 1, *members)  # GRP_COMDAT
    shoff = offsets["symtab"] + len(table) + len(contents)

    def name_offset(name):
        return names.index(b"\0" + name.encode() + b"\0") + 1

    symtab = 1 + len(sections) + len(groups)
    headers = [struct.pack("<2I4Q2I2Q", 0, 0, 0, 0, 0, 0, 0, 0, 0, 0)]
    for section, at in zip(sections, placed):
        name, flags, address, size = section[:4]
        headers.append(struct.pack("<2I4Q2I2Q", name_offset(name), 8 if at is None else 1, flags, address,
                                   at or 0, size, 0, 0, 1, 0))
    for name, members in groups.items():
        index = 1 + len(symbols) - len(signatures) + signatures.index(name)
        headers.append(struct.pack("<2I4Q2I2Q", name_offset(".group"), 17, 0, 0, group_at[name],
                                   4 * (len(members) + 1), symtab, index, 4, 4))
    headers.append(struct.pack("<2I4Q2I2Q", name_offset(".symtab"), 2, 0, 0, offsets["symtab"], len(table),
                               symtab + 1, 1, 8, 24))
    headers.append(struct.pack("<2I4Q2I2Q", name_offset(".strtab"), 3, 0, 0, offsets["strtab"], len(strings),
                               0, 0, 1, 0))
    headers.append(struct.pack("<2I4Q2I2Q", name_offset(".shstrtab"), 3, 0, 0, offsets["shstrtab"], len(names),
                               0, 0, 1, 0))
    header = b"\x7fELF\x02\x01\x01" + b"\0" * 9 + struct.pack(
        "<2HI3QI6H", 1, 62, 1, 0, 0, shoff, 0, 64, 0, 0, 64, len(headers), len(headers) - 1)
    return header + names + strings + table + contents + b"".join(headers)


def archive(members):
    """A GNU ar archive; names of 16 characters or more go in the long-name table."""
    def entry(name, data):
        header = f"{name:16}{0:<12}{0:<6}{0:<6}{644:<8}{len(data):<10}`\n".encode()
        return header + data + (b"\n" if len(data) % 2 else b"")
    table, names = b"", {}
    for name in members:
        if len(name) >= 16:
            names[name] = f"/{len(table)}"
            table += name.encode() + b"/\n"
        else:
            names[name] = name + "/"
    out = b"!<arch>\n" + (entry("//", table) if table else b"")
    return out + b"".join(entry(names[name], data) for name, data in members.items())


# Synthetic links: what a GNU-ld-like link of driver, pad and library gives.

Entry = collections.namedtuple("Entry", "output file member section size align")


def entries(pad, driver, pad_object):
    """The input sections in link order (code first, then data)."""
    out = [Entry(".text", driver, None, n, s, 16) for n, f, s, *_ in DRIVER[:2]]
    out.append(Entry(".text", CRT, None, ".text", 0x26, 16))
    out += [Entry(".text", driver, None, n, s, 16) for n, f, s, *_ in DRIVER[2:] if f & 0x4]
    if pad:
        out.append(Entry(".text", pad_object, None, ".text", pad, 1))
    for member, sections in LIBRARY.items():
        out += [Entry(".text", "pffft/libpffft.a", member, n, s, 64) for n, f, s, *_ in sections if f & 0x4]
    out.append(Entry(".rodata", driver, None, ".rodata", 0x20, 16))
    out.append(Entry(".rodata", "pffft/libpffft.a", "pffft.c.o", ".rodata", 0x40, 16))
    return out


def place(order):
    """[(Entry, address)] and {output: (address, size)}; .text at 0x1000, .rodata at 0x8000."""
    placed, outputs = [], {}
    cursor = {".text": 0x1000, ".rodata": 0x8000, ".debug_info": 0x1100}
    for e in order:
        address = -(-cursor[e.output] // e.align) * e.align
        placed.append((e, address))
        cursor[e.output] = address + e.size
        start = outputs.get(e.output, (address, 0))[0]
        outputs[e.output] = (start, cursor[e.output] - start)
    return placed, outputs


def gnu_map(placed, outputs, symbols, gold=False):
    lines = ["Archive member included to satisfy reference by file (symbol)", "",
             "Discarded input sections", "",
             " .note.GNU-stack", "                0x0000000000000000        0x0 pffft/libpffft.a(pffft.c.o)", ""]
    lines += ["Memory map" if gold else "Linker script and memory map", ""]
    if not gold:
        lines += [f"LOAD {f}" for f in sorted({e.file for e, _ in placed})]
    for output in outputs:
        start, size = outputs[output]
        lines += ["", f"{output:15} 0x{start:016x} {size:#10x}", f" *({output} {output}.*)"]
        for e, address in placed:
            if e.output != output:
                continue
            file = f"{e.file}({e.member})" if e.member else e.file
            if e.file == "*fill*":
                lines.append(f" ** fill        0x{address:016x} {e.size:#10x}" if gold else
                             f" *fill*         0x{address:016x} {e.size:#10x} ")
                continue
            if len(e.section) > 13:
                lines += [f" {e.section}", f"                0x{address:016x} {e.size:#10x} {file}"]
            else:
                lines.append(f" {e.section:14} 0x{address:016x} {e.size:#10x} {file}")
            lines += [f"                0x{value:016x}                {name}"
                      for name, value in symbols if address <= value < address + max(e.size, 1)]
            lines.append(" ** fill        0x0000000000000000        0x0" if gold else
                         " *fill*         0x0000000000000000        0x0 ")
    return "\n".join(lines) + "\n"


def table_map(placed, outputs, symbols, mold=False):
    if mold:
        lines = ["               VMA       Size Align Out     In      Symbol",
                 "                 0         64     8 EHDR"]

        def row(address, size, align, indent, text):
            return f"{('0' if address == 0 else hex(address)):>18} {size:>10} {align:>5} {' ' * indent}{text}"
    else:
        lines = ["             VMA              LMA     Size Align Out     In      Symbol"]

        def row(address, size, align, indent, text):
            return f"{address:>16x} {address:>16x} {size:>8x} {align:>5} {' ' * indent}{text}"
    for output in outputs:
        start, size = outputs[output]
        lines.append(row(start, size, 64, 0, output))
        for e, address in placed:
            if e.output == output:
                file = f"{e.file}({e.member})" if e.member else e.file
                lines.append(row(address, e.size, e.align, 8, f"{file}:({e.section})"))
                lines += [row(value, 0, 1, 16, name) for name, value in symbols
                          if address <= value < address + max(e.size, 1)]
    lines.append(row(0, 0x1b, 1, 0, ".comment"))
    lines.append(row(0, 0x1b, 1, 8, "<internal>:(.comment)"))
    return "\n".join(lines) + "\n"


MAPS = {"bfd": gnu_map, "gold": lambda *a: gnu_map(*a, gold=True),
        "lld": table_map, "mold": lambda *a: table_map(*a, mold=True)}


class Family:
    """A synthetic build tree with a layout family; hooks change one link."""

    def __init__(self, root, fmt="bfd", reorder=None, edit=None, pads=PADS, name="bench_fft", stamp="s1"):
        self.root = Path(root)
        self.root.mkdir(parents=True, exist_ok=True)
        (self.root / "pffft").mkdir(exist_ok=True)
        (self.root / "pffft/libpffft.a").write_bytes(archive({
            m: elf([(n, f, 0, s, None, *g) for n, f, s, *g in sections]) for m, sections in LIBRARY.items()}))
        manifest = [f"archive\t{self.root}/pffft/libpffft.a", f"linkdir\t{self.root}", f"stamp\t{stamp}"]
        # One driver object for the family, one pad object per variant.
        driver = "CMakeFiles/bench_fft_driver.dir/bench_fft.cpp.o"
        (self.root / driver).parent.mkdir(parents=True, exist_ok=True)
        (self.root / driver).write_bytes(elf([(n, f, 0, s, None, *g) for n, f, s, *g in DRIVER]))
        self.paths = {}
        for pad in pads:
            target = name if pad == 0 else f"{name}-pad{pad}"
            pad_object = f"CMakeFiles/bench_fft_pad{pad}.dir/layout_pad.S.o"
            objects = [driver]
            if pad:
                (self.root / pad_object).parent.mkdir(parents=True, exist_ok=True)
                (self.root / pad_object).write_bytes(elf([(".text", CODE, 0, pad)]))
                objects.append(pad_object)
            order = entries(pad, driver, pad_object)
            if reorder:
                order = reorder(pad, order) or order
            placed, outputs = place(order)
            startup = next(a for e, a in placed if e.file == driver and e.section == ".text.startup")
            symbols = [("main", startup + 0x10), (link_map.STAMP, 0x7000)]
            for e, address in placed:
                if e.file == pad_object:
                    symbols += [(link_map.PAD_START, address), (link_map.PAD_END, address + e.size)]
            outputs[".data"] = (0x9000 + pad // 64 * 64, 0x10)
            sections = [(o, CODE if o == ".text" else 0 if o.startswith(".debug") else DATA, a, s)
                        for o, (a, s) in outputs.items()]
            sections.append((".note.gnu.property", DATA, 0x300, len(PROPERTY), PROPERTY))
            sections.append((".rodata.stamp", DATA, 0x7000, len(stamp) + 1, stamp.encode() + b"\0"))
            if edit:
                placed, outputs, symbols, sections = edit(pad, placed, outputs, symbols, sections) or (
                    placed, outputs, symbols, sections)
            exe = self.root / target
            exe.write_bytes(elf(sections, symbols))
            Path(f"{exe}.map").write_text(MAPS[fmt](placed, outputs, symbols))
            self.paths[pad] = exe
            manifest.append("\t".join(["exe", str(pad), str(exe), f"{exe}.map"] + [str(self.root / o) for o in objects]))
        (self.root / link_map.MANIFEST).write_text("\n".join(manifest) + "\n")

    @property
    def plain(self):
        return str(self.paths[0])


def move_after(order, predicate, anchor):
    """Move the entries matching predicate to just after the first entry matching anchor."""
    moving = [e for e in order if predicate(e)]
    rest = [e for e in order if not predicate(e)]
    at = next(i for i, e in enumerate(rest) if anchor(e)) + 1
    return rest[:at] + moving + rest[at:]


def is_pad(e):
    return e.file.endswith("layout_pad.S.o")


class LayoutCheck(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    def family(self, **options):
        return Family(self.root / "tree", **options)

    def fails(self, message, **options):
        family = self.family(**options)
        with self.assertRaises(ValueError) as caught:
            link_map.check_family(family.plain)
        self.assertIn(message, str(caught.exception))

    def test_correct_family_passes_in_every_format(self):
        for fmt in MAPS:
            with self.subTest(fmt):
                family = Family(self.root / fmt, fmt=fmt)
                layouts = link_map.check_family(family.plain)
                self.assertEqual([layout.pad for layout in layouts], list(PADS))
                # The library is 64-byte aligned: 480 bytes move it by 448.
                self.assertEqual(layouts[1].code_shift, 448)
                self.assertEqual(len({layout.code_shift for layout in layouts}), len(PADS))
                self.assertEqual(layouts[1].moved, ((".data", 448),))
                self.assertEqual(layouts[0].main, 0x1050)

    def test_missing_manifest_map_or_executable(self):
        family = self.family()
        os.remove(self.root / "tree" / link_map.MANIFEST)
        with self.assertRaisesRegex(ValueError, "no bench_fft-pads.txt"):
            link_map.check_family(family.plain)
        family = self.family()
        os.remove(f"{family.paths[1856]}.map")
        with self.assertRaisesRegex(ValueError, "its linker map is missing"):
            link_map.check_family(family.plain)
        family = self.family()
        os.remove(family.paths[720])
        with self.assertRaisesRegex(ValueError, "cannot read"):
            link_map.check_family(family.plain)

    def test_manifest_lines(self):
        family = self.family()
        path = self.root / "tree" / link_map.MANIFEST
        text = path.read_text()
        for bad in (text.replace("archive\t", "archive\tx\narchive\t"),  # two archives
                    text.replace("stamp\t", "stamp\tx\nstamp\t"),      # two stamps
                    "\n".join(line for line in text.splitlines() if not line.startswith("stamp")) + "\n",
                    text + "stray line\n",
                    "\n".join(text.splitlines()[:4]) + "\n"):           # only the plain build
            path.write_text(bad)
            with self.assertRaises(ValueError):
                link_map.check_family(family.plain)
        # Eight lines, one pad twice: read_manifest() itself refuses it.
        path.write_text(text.replace("exe\t720\t", "exe\t480\t"))
        with self.assertRaisesRegex(ValueError, "a pad listed twice"):
            link_map.read_manifest(str(path))
        path.write_text(text)
        with self.assertRaisesRegex(ValueError, "describes"):
            link_map.check_family(str(family.paths[480]))

    def test_linker_fill_ends_a_code_section(self):
        # A linker script ending .text with . = ALIGN(64): GNU ld and gold list the fill.
        def reorder(pad, order):
            return order + [Entry(".text", "*fill*", None, "*fill*", 0x20, 1)]
        for fmt in ("bfd", "gold"):
            with self.subTest(fmt):
                family = Family(self.root / fmt, fmt=fmt, reorder=reorder)
                self.assertEqual(len(link_map.check_family(family.plain)), len(PADS))

        def edit(pad, placed, outputs, symbols, sections):
            # .text 32 bytes longer than what the map lists in it
            outputs[".text"] = (outputs[".text"][0], outputs[".text"][1] + 0x20)
            return placed, outputs, symbols, [(n, f, a, s + 0x20 if n == ".text" else s, *r)
                                              for n, f, a, s, *r in sections]
        self.fails("does not reach the end of .text", edit=edit)

    def test_debug_sections_do_not_count(self):
        # Debug sections have their own addresses, which can overlap .text's.
        def reorder(pad, order):
            return order + [Entry(".debug_info", "CMakeFiles/bench_fft_driver.dir/bench_fft.cpp.o", None,
                                  ".debug_info", 0x40000, 1)]
        for fmt in MAPS:
            with self.subTest(fmt):
                family = Family(self.root / fmt, fmt=fmt, reorder=reorder)
                self.assertEqual(len(link_map.check_family(family.plain)), len(PADS))

    def test_seven_layouts_fail(self):
        family = self.family()
        path = self.root / "tree" / link_map.MANIFEST
        path.write_text("\n".join(path.read_text().splitlines()[:-1]) + "\n")
        with self.assertRaisesRegex(ValueError, "not a manifest of 8 executables"):
            link_map.check_family(family.plain)

    def test_cross_reference_table_is_skipped(self):
        family = Family(self.root / "lld", fmt="lld")
        for exe in family.paths.values():
            path = Path(f"{exe}.map")
            path.write_text(path.read_text() + "\nCross Reference Table\n\nSymbol                File\n"
                            "main                  CMakeFiles/bench_fft_driver.dir/bench_fft.cpp.o\n")
        self.assertEqual(len(link_map.check_family(family.plain)), len(PADS))
        # A blank line inside the table part of an lld map is still an error.
        path = Path(f"{family.paths[480]}.map")
        lines = path.read_text().splitlines()
        path.write_text("\n".join(lines[:5] + [""] + lines[5:]) + "\n")
        with self.assertRaisesRegex(ValueError, "map line not understood"):
            link_map.check_family(family.plain)
        family = self.family()
        for exe in family.paths.values():
            path = Path(f"{exe}.map")
            path.write_text(path.read_text() + "\nCross Reference Table\n\nSymbol                File\n"
                            "main                  CMakeFiles/bench_fft.dir/bench_fft.cpp.o\n")
        self.assertEqual(len(link_map.check_family(family.plain)), len(PADS))

    def test_other_inputs_compared_by_resolved_path(self):
        def reorder(pad, order):
            if pad == 720:
                return [e._replace(file="./" + CRT) if e.file == CRT else e for e in order]
        self.assertEqual(len(link_map.check_family(self.family(reorder=reorder).plain)), len(PADS))

    def test_property_notes_must_match(self):
        def edit(pad, placed, outputs, symbols, sections):
            if pad == 1424:  # a pad object without the notes clears the features
                sections = [(n, f, a, s, PROPERTY[:-8] + bytes(8)) if n == ".note.gnu.property" else (n, f, a, s, *r)
                            for n, f, a, s, *r in sections]
            return placed, outputs, symbols, sections
        self.fails("other GNU property notes than the plain build", edit=edit)

    def test_unknown_map_format(self):
        family = self.family()
        Path(f"{family.paths[480]}.map").write_text("Some other linker's map\n")
        with self.assertRaisesRegex(ValueError, "not a GNU ld, gold, lld or mold map"):
            link_map.check_family(family.plain)

    def test_line_naming_the_library_not_understood(self):
        family = self.family()
        path = Path(f"{family.paths[816]}.map")
        path.write_text(path.read_text().replace(" .text          0x", " .text  pffft/libpffft.a(?) 0x", 1))
        with self.assertRaisesRegex(ValueError, "map line not understood"):
            link_map.check_family(family.plain)
        for fmt in ("lld", "mold"):
            family = Family(self.root / fmt, fmt=fmt)
            path = Path(f"{family.paths[816]}.map")
            path.write_text(path.read_text() + "garbage\n")
            with self.assertRaisesRegex(ValueError, "map line not understood"):
                link_map.check_family(family.plain)

    def test_wrapped_record_without_name_fails(self):
        family = self.family()
        path = Path(f"{family.paths[480]}.map")
        lines = path.read_text().splitlines()
        at = next(i for i, line in enumerate(lines) if line == " .text.unlikely")
        del lines[at]
        path.write_text("\n".join(lines) + "\n")
        with self.assertRaisesRegex(ValueError, "map line not understood"):
            link_map.check_family(family.plain)

    def test_truncated_map_fails(self):
        for fmt in MAPS:
            family = Family(self.root / fmt, fmt=fmt)
            path = Path(f"{family.paths[1136]}.map")
            lines = path.read_text().splitlines()
            at = next(i for i, line in enumerate(lines) if "pffft_common.c.o" in line)
            path.write_text("\n".join(lines[:at]) + "\n")
            with self.subTest(fmt), self.assertRaisesRegex(ValueError, "cut off"):
                link_map.check_family(family.plain)

    def test_code_with_a_data_name_is_code(self):
        global LIBRARY
        saved = LIBRARY
        LIBRARY = {**saved, "pffft_common.c.o": [(".text", CODE, 0x90), (".rodata.fast", CODE, 0x20)]}
        try:
            # Linked with the code: fine.
            self.assertEqual(len(link_map.check_family(self.family().plain)), len(PADS))

            def fast(e):
                return e.section == ".rodata.fast"

            def reorder(pad, order):
                # Placed among the data, which does not move with the pads.
                return [e for e in order if not fast(e)] + [e._replace(output=".rodata") for e in order if fast(e)]
            self.fails("not in the executable's code", reorder=reorder)

            def reorder(pad, order):
                # Placed in front of the code.
                return [e for e in order if fast(e)] + [e for e in order if not fast(e)]
            self.fails("library code before", reorder=reorder)
        finally:
            LIBRARY = saved

    def test_folded_library_code_fails(self):
        def reorder(pad, order):
            # Identical code folding: the library's pffft_common.c.o .text is
            # left out (listed as discarded, or not at all); its data stays.
            return [e for e in order if e.member != "pffft_common.c.o"] + [
                Entry(".rodata", "pffft/libpffft.a", "pffft_common.c.o", ".rodata", 8, 8)]
        self.fails("not all code of", reorder=reorder)

    def test_section_of_another_size_fails(self):
        def edit(pad, placed, outputs, symbols, sections):
            if pad == 1424:
                placed = [(e._replace(size=0x3f0) if e.member == "pffft.c.o" and e.output == ".text" else e, a)
                          for e, a in placed]
            return placed, outputs, symbols, sections
        self.fails("another size than in its object", edit=edit)

    def test_requested_size_differs(self):
        # Object, map and labels agree on 720 bytes, the manifest asks for 730.
        family = self.family()
        path = self.root / "tree" / link_map.MANIFEST
        path.write_text(path.read_text().replace("exe\t720\t", "exe\t730\t"))
        with self.assertRaisesRegex(ValueError, "the pad is not 730 bytes"):
            link_map.check_family(family.plain)

    def test_stamp_of_another_configure_fails(self):
        # Reconfigured after the links: the manifest has a new stamp, the executables the old one.
        family = self.family()
        path = self.root / "tree" / link_map.MANIFEST
        path.write_text(path.read_text().replace("stamp\ts1", "stamp\ts2"))
        with self.assertRaisesRegex(ValueError, "built before the tree was last configured"):
            link_map.check_family(family.plain)

        def edit(pad, placed, outputs, symbols, sections):
            if pad == 1424:  # one variant from the configure before
                sections = [(n, f, a, s, b"s0\0") if n == ".rodata.stamp" else (n, f, a, s, *r)
                            for n, f, a, s, *r in sections]
            return placed, outputs, symbols, sections
        self.fails("bench_fft-pad1424: built before the tree was last configured", edit=edit)

        def edit(pad, placed, outputs, symbols, sections):
            return placed, outputs, [x for x in symbols if x[0] != link_map.STAMP], sections
        self.fails("no pffft_bench_layout_stamp", edit=edit)

    def test_own_driver_object_fails(self):
        family = self.family()
        own = self.root / "tree/CMakeFiles/bench_fft-pad1136.dir/bench_fft.cpp.o"
        own.parent.mkdir(parents=True)
        own.write_bytes((self.root / "tree/CMakeFiles/bench_fft_driver.dir/bench_fft.cpp.o").read_bytes())
        path = self.root / "tree" / link_map.MANIFEST
        lines = [line.replace("bench_fft_driver.dir", "bench_fft-pad1136.dir") if "\t1136\t" in line else line
                 for line in path.read_text().splitlines()]
        path.write_text("\n".join(lines) + "\n")
        with self.assertRaisesRegex(ValueError, "does not link the driver object"):
            link_map.check_family(family.plain)

    def test_group_section_left_out(self):
        global LIBRARY, DRIVER
        saved_library, saved_driver = LIBRARY, DRIVER
        # i686 PIC thunks: COMDAT code in each object, the linker keeps one copy.
        thunk = (".text.__x86.get_pc_thunk.bx", CODE | 0x200, 4, "__x86.get_pc_thunk.bx")
        LIBRARY = {**saved_library, "pffft_common.c.o": saved_library["pffft_common.c.o"] + [thunk]}
        DRIVER = saved_driver + [thunk]

        def drop(*owners):
            def reorder(pad, order):
                return [e for e in order if not (e.section == thunk[0] and (e.member or "driver") in owners)]
            return reorder
        try:
            # Both copies linked: both owners are in the map.
            kept = Family(self.root / "both")
            lines = Path(f"{kept.plain}.map").read_text().splitlines()
            owners = [lines[i + 1].rsplit(" ", 1)[1] for i, line in enumerate(lines) if line == " " + thunk[0]]
            self.assertEqual(owners, ["CMakeFiles/bench_fft_driver.dir/bench_fft.cpp.o",
                                      "pffft/libpffft.a(pffft_common.c.o)"])
            self.assertEqual(len(link_map.check_family(kept.plain)), len(PADS))
            # The library's copy discarded, the driver's kept: accepted.
            self.assertEqual(len(link_map.check_family(Family(self.root / "one", reorder=drop(
                "pffft_common.c.o")).plain)), len(PADS))
            # Both copies discarded (folded away): refused.
            self.fails("not all code of", reorder=drop("pffft_common.c.o", "driver"))
        finally:
            LIBRARY, DRIVER = saved_library, saved_driver

    def test_empty_group_signature_is_no_excuse(self):
        global LIBRARY, DRIVER
        saved_library, saved_driver = LIBRARY, DRIVER
        # Signatures given by section symbols read as "": two unrelated groups.
        DRIVER = saved_driver + [(".text.bar", CODE | 0x200, 0x10, "")]
        LIBRARY = {**saved_library, "pffft_common.c.o": saved_library["pffft_common.c.o"]
                   + [(".text.baz", CODE | 0x200, 0x10, "")]}
        try:
            def reorder(pad, order):
                return [e for e in order if e.section != ".text.baz"]
            self.fails("not all code of", reorder=reorder)
        finally:
            LIBRARY, DRIVER = saved_library, saved_driver

    def test_group_partly_kept_in_one_object_fails(self):
        global DRIVER
        saved = DRIVER
        # Two equal functions in one group of the driver; identical-code folding
        # keeps one: the group's other copy is from the same object, so no excuse.
        DRIVER = saved + [(".text._Z1fv", CODE | 0x200, 0x10, "grp"), (".text._Z1gv", CODE | 0x200, 0x10, "grp")]
        try:
            self.assertEqual(len(link_map.check_family(self.family().plain)), len(PADS))

            def reorder(pad, order):
                return [e for e in order if e.section != ".text._Z1gv"]
            self.fails("not all code of", reorder=reorder)
        finally:
            DRIVER = saved

    def test_member_never_extracted(self):
        global LIBRARY
        saved = LIBRARY
        # As on targets without the 8-lane backend: a member nothing references.
        LIBRARY = {**saved, "pffft_prefetch_tu.c.o": [(".text", CODE, 0x20)]}
        try:
            def unlinked(pad, order):
                return [e for e in order if e.member != "pffft_prefetch_tu.c.o"]
            self.assertEqual(len(link_map.check_family(self.family(reorder=unlinked).plain)), len(PADS))

            def once(pad, order):
                return unlinked(pad, order) if pad == 816 else order
            self.fails("the library's code differs from the plain build's", reorder=once)

            def dropped(pad, order):
                # Linked (its data is in the map), but its code is not.
                order = unlinked(pad, order)
                return order + [Entry(".rodata", "pffft/libpffft.a", "pffft_prefetch_tu.c.o", ".rodata", 8, 8)]
            self.fails("not all code of", reorder=dropped)
        finally:
            LIBRARY = saved

    def test_missing_pad_and_wrong_pad(self):
        def reorder(pad, order):
            return [e for e in order if not (pad == 720 and is_pad(e))]
        self.fails("not all code of", reorder=reorder)

        def edit(pad, placed, outputs, symbols, sections):
            if pad == 720:
                symbols = [s for s in symbols if s[0] != link_map.PAD_END]
            return placed, outputs, symbols, sections
        self.fails("the pad is not 720 bytes", edit=edit)

        def edit(pad, placed, outputs, symbols, sections):
            if pad == 720:
                symbols = [(n, v + 1 if n == link_map.PAD_START else v) for n, v in symbols]
            return placed, outputs, symbols, sections
        self.fails("the pad is not 720 bytes", edit=edit)

    def test_extra_pad_record(self):
        def reorder(pad, order):
            if pad == 816:
                extra = [e for e in order if is_pad(e)][0]
                return order + [extra]
        self.fails("not all code of", reorder=reorder)

    def test_plain_build_with_pad_labels(self):
        def edit(pad, placed, outputs, symbols, sections):
            if pad == 0:
                symbols = symbols + [(link_map.PAD_START, 0x1000), (link_map.PAD_END, 0x1000)]
            return placed, outputs, symbols, sections
        self.fails("the plain build has a pad", edit=edit)

    def test_variant_given_as_plain(self):
        # Copy a variant over bench_fft, with its map.
        family = self.family()
        for suffix in ("", ".map"):
            Path(family.plain + suffix).write_bytes(Path(f"{family.paths[480]}{suffix}").read_bytes())
        with self.assertRaises(ValueError):
            link_map.check_family(family.plain)

    def test_executable_copied_beside_another_map(self):
        family = self.family()
        family.paths[1856].write_bytes(Path(family.plain).read_bytes())
        with self.assertRaisesRegex(ValueError, "not the map of"):
            link_map.check_family(family.plain)
        family = Family(self.root / "other")
        Path(family.plain).write_bytes(family.paths[480].read_bytes())
        with self.assertRaisesRegex(ValueError, "not the map of"):
            link_map.check_family(family.plain)

    def test_stale_executable_fails(self):
        family = self.family()
        later = os.stat(family.paths[1696]).st_mtime + 10
        os.utime(self.root / "tree/pffft/libpffft.a", (later, later))
        with self.assertRaisesRegex(ValueError, "older than the library"):
            link_map.check_family(family.plain)
        # 50 ns newer is newer too.
        family = Family(self.root / "ns")
        built = 1_700_000_000_000_000_000
        for exe in family.paths.values():
            os.utime(exe, ns=(built, built))
            os.utime(f"{exe}.map", ns=(built, built))
        for path in (self.root / "ns").rglob("*.o"):
            os.utime(path, ns=(built, built))
        os.utime(self.root / "ns/pffft/libpffft.a", ns=(built + 50, built + 50))
        with self.assertRaisesRegex(ValueError, "older than the library"):
            link_map.check_family(family.plain)

    def test_main(self):
        def edit(pad, placed, outputs, symbols, sections):
            return placed, outputs, symbols + [("main", 0x1004)], sections
        self.fails("expected one main", edit=edit)

        def edit(pad, placed, outputs, symbols, sections):
            return placed, outputs, [s for s in symbols if s[0] != "main"], sections
        self.fails("expected one main", edit=edit)

        def edit(pad, placed, outputs, symbols, sections):
            lib = next(a for e, a in placed if e.member == "pffft.c.o")
            return placed, outputs, [(n, lib if n == "main" else v) for n, v in symbols], sections
        self.fails("expected one main, in the driver", edit=edit)

        def edit(pad, placed, outputs, symbols, sections):
            return placed, outputs, [(n, v + 4 if n == "main" and pad == 1856 else v) for n, v in symbols], sections
        self.fails("main moved", edit=edit)

    def test_pad_between_startup_and_driver_text_fails(self):
        # GNU ld groups .text.startup (main) in front: a pad linked before the
        # driver leaves main in place but moves the driver's .text.
        def reorder(pad, order):
            if pad == 1136:
                return move_after(order, is_pad, lambda e: e.section == ".text.startup")
        self.fails("driver code after the pad", reorder=reorder)

    def test_library_code_before_the_pad_fails(self):
        for section in (".text", ".text.unlikely", ".text._ZN4pass2Ev"):
            global LIBRARY
            saved = LIBRARY
            LIBRARY = {**saved, "pffft_common.c.o": [(section, CODE, 0x90)]}
            try:
                def reorder(pad, order):
                    return move_after(order, lambda e: e.member == "pffft_common.c.o",
                                      lambda e: e.section == ".text._Z3foov")
                with self.subTest(section):
                    self.fails("library code before the pad", reorder=reorder)
            finally:
                LIBRARY = saved

    def test_pad_after_the_library_fails(self):
        def reorder(pad, order):
            return move_after(order, is_pad, lambda e: e.member == "pffft_common.c.o")
        self.fails("library code before the pad", reorder=reorder)

    def test_plain_build_with_library_first_fails(self):
        def reorder(pad, order):
            if pad == 0:
                lib = [e for e in order if e.member and e.output == ".text"]
                return lib + [e for e in order if e not in lib]
        self.fails("library code before the driver", reorder=reorder)

    def test_two_library_shifts_fail(self):
        def edit(pad, placed, outputs, symbols, sections):
            if pad == 1424:
                placed = [(e, a + 64 if e.member == "pffft_common.c.o" and e.output == ".text" else a)
                          for e, a in placed]
                start, size = outputs[".text"]
                outputs[".text"] = (start, size + 64)
                sections = [(n, f, a, s + 64 if n == ".text" else s, *rest) for n, f, a, s, *rest in sections]
            return placed, outputs, symbols, sections
        self.fails("not by one amount", edit=edit)

    def test_linker_stubs_are_named(self):
        # GNU ld on AArch64 with the Cortex-A53 erratum 843419 workaround: a
        # page-aligned stub section after the library's first member in one
        # layout moves the second member by one more page.
        def reorder(pad, order):
            if pad == 720:
                at = next(i for i, e in enumerate(order) if e.member == "pffft.c.o" and e.output == ".text") + 1
                return order[:at] + [Entry(".text", "linker stubs", None, ".text.stub", 0x10, 4096)] + order[at:]
        family = self.family(reorder=reorder)
        with self.assertRaises(ValueError) as caught:
            link_map.check_family(family.plain)
        self.assertIn("not by one amount; the linker added stubs", str(caught.exception))

        # The same stub in one layout without moving the library: other code.
        def reorder(pad, order):
            if pad == 720:
                return order + [Entry(".text", "linker stubs", None, ".text.stub", 0x10, 16)]
        self.fails("other code than in the plain build; the linker added stubs", reorder=reorder)
        # Code from another file is not called a stub, nor is a member of an
        # archive named "linker stubs", and unchanged stubs in every layout
        # are not blamed for other extra code.
        def extra(entry, stub_everywhere=False):
            def reorder(pad, order):
                out = list(order)
                if stub_everywhere:
                    out.append(Entry(".text", "linker stubs", None, ".text.stub", 0x10, 16))
                if pad == 720:
                    out.append(entry)
                return out
            return reorder
        for entry, everywhere in ((Entry(".text", "other/extra.o", None, ".text", 0x10, 16), False),
                                  (Entry(".text", "linker stubs", "extra.o", ".text", 0x10, 16), False),
                                  (Entry(".text", "other/extra.o", None, ".text", 0x10, 16), True)):
            family = self.family(reorder=extra(entry, everywhere))
            with self.assertRaises(ValueError) as caught:
                link_map.check_family(family.plain)
            self.assertTrue(str(caught.exception).endswith(": other code than in the plain build"),
                            str(caught.exception))
        # Nor is an object file of the link that is named "linker stubs".
        family = self.family(reorder=extra(Entry(".text", "linker stubs", None, ".text", 0x10, 16)))
        with open(os.path.join(family.root, "linker stubs"), "wb"):
            pass
        with self.assertRaises(ValueError) as caught:
            link_map.check_family(family.plain)
        self.assertTrue(str(caught.exception).endswith(": other code than in the plain build"),
                        str(caught.exception))

    def test_driver_moved_fails(self):
        def reorder(pad, order):
            if pad == 480:
                text, comdat = (next(e for e in order if e.section == name and e.member is None and e.file != CRT)
                                for name in (".text", ".text._Z3foov"))
                return [comdat if e == text else text if e == comdat else e for e in order]
        self.fails("the driver's code moved", reorder=reorder)

    def test_same_shift_twice_fails(self):
        # 470 and 480 bytes both move the 64-byte aligned library by 448.
        self.fails("the same code shift", pads=(0, 470, 480, 720, 816, 1136, 1424, 1696))

    def test_zero_shift_fails(self):
        def edit(pad, placed, outputs, symbols, sections):
            # The plain build's library lies 448 bytes higher, where pad 480 puts it.
            if pad == 0:
                placed = [(e, a + 448 if e.member and e.output == ".text" else a) for e, a in placed]
                outputs[".text"] = (outputs[".text"][0], outputs[".text"][1] + 448)
                sections = [(n, f, a, s + 448 if n == ".text" else s, *rest) for n, f, a, s, *rest in sections]
            return placed, outputs, symbols, sections
        self.fails("two pads give the same code shift ([0, 0,", edit=edit)

    def test_extra_code_in_a_variant_fails(self):
        def reorder(pad, order):
            if pad == 1696:
                return order + [Entry(".text", "other/extra.o", None, ".text", 0x10, 16)]
        self.fails("other code than in the plain build", reorder=reorder)

    def test_same_file_name_at_another_path_fails(self):
        def reorder(pad, order):
            if pad == 480:
                return [e._replace(file="elsewhere/libpffft.a") if e.member == "pffft_common.c.o" else e
                        for e in order]
        self.fails("is not part of", reorder=reorder)

    def test_repeated_section_names(self):
        global LIBRARY
        saved = LIBRARY
        LIBRARY = {**saved, "pffft_common.c.o": [(".text", CODE, 0x90), (".text", CODE, 0x90)]}
        try:
            layouts = link_map.check_family(self.family().plain)
            self.assertEqual(len(layouts), len(PADS))
            # One copy dropped from a map.

            def reorder(pad, order):
                if pad == 816:
                    at = next(i for i, e in enumerate(order) if e.member == "pffft_common.c.o")
                    return order[:at] + order[at + 1:]
            self.fails("not all code of", reorder=reorder)
        finally:
            LIBRARY = saved


def fake_launcher(calls, slow=None):
    """A sample() stand-in: times from slow(label, pad, repeat), else 100 ns."""
    def run(executable, label, kind, operation, size, seconds, repeat, backend=None):
        calls.append((str(executable), label) + ((backend,) if backend else ()))
        name = Path(executable).name
        pad = int(name.rsplit("-pad", 1)[1]) if "-pad" in name else 0
        ns = slow(label, pad, repeat) if slow else 100.0
        return dict(zip(bench_compare.COLUMNS, [label, "float", "SSE1-x4", kind, operation, size, repeat,
                                                 10, 0.1, ns, 0]))
    return run


class Runs(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        self.saved = bench_compare.sample

    def tearDown(self):
        bench_compare.sample = self.saved
        self.tmp.cleanup()

    def run_tool(self, *args, slow=None):
        calls = []
        bench_compare.sample = fake_launcher(calls, slow)
        out = io.StringIO()
        with contextlib.redirect_stdout(out):
            bench_compare.main([str(a) for a in args])
        return calls, out.getvalue()

    def families(self):
        return Family(self.root / "base"), Family(self.root / "cand")

    def test_plain_run_unchanged(self):
        a, b = self.families()
        output = self.root / "plain.csv"
        saved = link_map.check_family

        def no_layouts(executable):
            raise AssertionError("a plain run read a layout family")
        link_map.check_family = no_layouts
        try:
            calls, text = self.run_tool(a.plain, b.plain, "--output", output, "--sizes", "96", "--kinds", "real",
                                        "--operations", "forward", "--samples", "3",
                                        slow=lambda label, pad, repeat: 100.0 + repeat + (5 if label == "candidate" else 0))
        finally:
            link_map.check_family = saved
        self.assertEqual([label for _, label in calls], ["baseline", "candidate", "candidate", "baseline",
                                                         "baseline", "candidate"])
        with open(output, newline="") as stream:
            lines = stream.read().splitlines()
        self.assertEqual(lines, [
            "build,precision,backend,kind,operation,n,repeat,iterations,seconds,ns_per_call,checksum",
            "baseline,float,SSE1-x4,real,forward,96,0,10,0.1,100.0,0",
            "candidate,float,SSE1-x4,real,forward,96,0,10,0.1,105.0,0",
            "candidate,float,SSE1-x4,real,forward,96,1,10,0.1,106.0,0",
            "baseline,float,SSE1-x4,real,forward,96,1,10,0.1,101.0,0",
            "baseline,float,SSE1-x4,real,forward,96,2,10,0.1,102.0,0",
            "candidate,float,SSE1-x4,real,forward,96,2,10,0.1,107.0,0"])
        self.assertIn("baseline ns   candidate ns     change  backends", text)
        self.assertIn("real         96  forward                        101.00         106.00     +4.95%", text)
        self.assertNotIn("pad", text)

    def test_backend_requests_per_build(self):
        a, b = self.families()
        calls, _ = self.run_tool(a.plain, b.plain, "--output", self.root / "req.csv", "--sizes", "96", "--kinds",
                                 "real", "--operations", "forward", "setup", "--samples", "2", "--backend",
                                 "native", "native+no-v3")
        self.assertEqual(sorted(set(calls)), sorted({(str(a.plain), "baseline", "native"),
                                                     (str(b.plain), "candidate", "native+no-v3")}))
        self.assertEqual(len(calls), 2 * 2 * 2)

    def test_pads_run_rows_and_verdicts(self):
        a, b = self.families()
        output = self.root / "pads.csv"
        calls, text = self.run_tool(a.plain, b.plain, "--pads", "--output", output, "--sizes", "96", "320",
                                    "--kinds", "real", "--operations", "forward", "--samples", "3",
                                    slow=lambda label, pad, repeat: 130.0 + pad / 100 if label == "candidate" else 100 + pad / 100)
        self.assertEqual(len(calls), 2 * 2 * len(PADS) * 3)
        with open(output, newline="") as stream:
            rows = list(csv.DictReader(stream))
        self.assertEqual(list(rows[0]), list(bench_compare.PAD_COLUMNS))
        self.assertEqual(len(rows), len(calls))
        self.assertEqual({(r["pad"], r["code_shift"]) for r in rows if r["build"] == "candidate"},
                         {(str(layout.pad), str(layout.code_shift)) for layout in link_map.check_family(b.plain)})
        self.assertIn("slower 2, faster 0, overlap 0", text)
        self.assertIn("candidate: static data moved by +0 +448 +704 +768 +1088 +1408 +1664 +1856 bytes: .data", text)
        self.assertIn("main at offset 0x50 / 0x50 modulo 4096", text)
        with self.assertRaises(SystemExit):
            wide_size_table.read_sweep(str(output))

    def test_medians_and_bands(self):
        a, b = self.families()
        # Per pad the baseline gives 100, 130, 101 ns over three repeats (median 101, mean
        # 110.3) plus pad / 16: per-pad medians 101, 131, 146, 152, 172, 190, 207, 217, so
        # the median over pads is (152 + 172) / 2 = 162 and the band 217 / 101 - 1; the
        # candidate is 200 ns slower: 362, band 417 / 301 - 1.
        times = (100.0, 130.0, 101.0)

        def slow(label, pad, repeat):
            return times[repeat] + pad / 16 + (200 if label == "candidate" else 0)
        _, text = self.run_tool(a.plain, b.plain, "--pads", "--output", self.root / "m.csv", "--sizes", "96",
                                "--kinds", "real", "--operations", "forward", "--samples", "3", slow=slow)
        self.assertIn("real         96  forward                        162.00         362.00   +123.46%     "
                      "114.9%     38.5%  slower   SSE1-x4 / SSE1-x4", text)

    def test_verdict_rule(self):
        self.assertEqual(bench_compare.verdict([100, 101], [102, 110]), "slower")
        self.assertEqual(bench_compare.verdict([100, 101], [90, 99]), "faster")
        self.assertEqual(bench_compare.verdict([100, 101], [101, 120]), "overlap")
        self.assertEqual(bench_compare.verdict([100, 101], [100, 101]), "overlap")

    def test_failed_check_exits_before_any_launch(self):
        a, b = self.families()
        b.paths[1856].write_bytes(Path(b.plain).read_bytes())  # the candidate's last variant
        calls = []
        bench_compare.sample = fake_launcher(calls)
        with contextlib.redirect_stdout(io.StringIO()), self.assertRaises(ValueError):
            bench_compare.main([a.plain, b.plain, "--pads", "--output", str(self.root / "x.csv")])
        self.assertEqual(calls, [])
        self.assertFalse((self.root / "x.csv").exists())

    def test_different_pad_lists_fail(self):
        a = Family(self.root / "base")
        b = Family(self.root / "cand", pads=PADS[:-1] + (1920,))
        calls = []
        bench_compare.sample = fake_launcher(calls)
        with contextlib.redirect_stdout(io.StringIO()), self.assertRaisesRegex(ValueError, "different pads"):
            bench_compare.main([a.plain, b.plain, "--pads", "--output", str(self.root / "x.csv")])
        self.assertEqual(calls, [])

    def test_notes(self):
        def moved(by):
            def edit(pad, placed, outputs, symbols, sections):
                return ([(e, a + by) for e, a in placed], {k: (v[0] + by, v[1]) for k, v in outputs.items()},
                        [(n, v + by) for n, v in symbols], [(n, f, a + by, s, *rest) for n, f, a, s, *rest in sections])
            return edit
        # The library is 64-byte aligned, so pads of 64 and 128 give one offset modulo 64.
        sixty_fours = tuple(range(0, 512, 64))
        a = Family(self.root / "base", pads=sixty_fours)
        b = Family(self.root / "cand", pads=sixty_fours, edit=moved(0x1000))
        _, text = self.run_tool(a.plain, b.plain, "--pads", "--output", self.root / "n.csv", "--sizes", "96",
                                "--kinds", "real", "--operations", "forward", "--samples", "1")
        self.assertIn("share one offset modulo 64", text)
        self.assertIn("main at offset 0x50 / 0x50", text)
        c = Family(self.root / "moved", pads=sixty_fours, edit=moved(0x20))
        _, text = self.run_tool(a.plain, c.plain, "--pads", "--output", self.root / "m.csv", "--sizes", "96",
                                "--kinds", "real", "--operations", "forward", "--samples", "1")
        self.assertIn("main at offset 0x50 / 0x70", text)
        self.assertIn("the drivers lie at different addresses", text)

        def still(pad, placed, outputs, symbols, sections):
            return placed, outputs, symbols, [(n, f, 0x9000 if n == ".data" else a, s, *rest) for n, f, a, s, *rest in sections]

        def uneven(pad, placed, outputs, symbols, sections):
            where = {".data": 0x9000 + pad, ".rodata": 0x8000 + (64 if pad == 480 else 0)}
            return placed, outputs, symbols, [(n, f, where.get(n, a), s, *rest) for n, f, a, s, *rest in sections]
        d, e = Family(self.root / "still", edit=still), Family(self.root / "uneven", edit=uneven)
        _, text = self.run_tool(d.plain, e.plain, "--pads", "--output", self.root / "s.csv", "--sizes", "96",
                                "--kinds", "real", "--operations", "forward", "--samples", "1")
        self.assertIn("baseline: static data did not move", text)
        self.assertIn("candidate: static data moved by +0 +64 +0 +0 +0 +0 +0 +0 bytes: .rodata", text)
        self.assertIn("candidate: static data moved by +0 +480 +720 +816 +1136 +1424 +1696 +1856 bytes: .data", text)

    def test_schedule_is_balanced(self):
        for index in range(20):
            first = collections.Counter()
            for repeat in range(5):
                order = bench_compare.pad_order(list(PADS), index, repeat)
                self.assertEqual(sorted(p for p, _ in order), list(PADS))
                self.assertEqual(sum(f for _, f in order), len(PADS) // 2)
                first.update(p for p, f in order if f)
            for pad in PADS:
                self.assertLessEqual(abs(2 * first[pad] - 5), 1)



class TableResearchFlow(unittest.TestCase):
    """The documented dispatch-table comparison, run through bench_compare.py and
    read by wide_size_table.py."""

    def test_same_build_backend_requests(self):
        with tempfile.TemporaryDirectory() as tmp:
            # A driver that honours its BACKEND argument: 4 lanes for native,
            # 8 for w8, which runs at half the time.
            driver = Path(tmp) / "bench_fft"
            driver.write_text('#!/bin/sh\n'
                              'case "$6" in\n'
                              '  w8) b=SSE1-x8; t=100 ;;\n'
                              '  native) b=SSE1+v3-x4; t=200 ;;\n'
                              '  *) exit 1 ;;\n'
                              'esac\n'
                              'echo "float,$b,$1,$2,$3,0,10,0.1,$t,0"\n')
            driver.chmod(0o755)
            output = Path(tmp) / "sweep.csv"
            with contextlib.redirect_stdout(io.StringIO()):
                bench_compare.main([str(driver), str(driver), "--backend", "native", "w8", "--labels", "native4",
                                    "wide", "--operations", "all", "--samples", "3", "--kinds", "real",
                                    "--sizes", "128", "256", "--output", str(output)])
            sweep = wide_size_table.read_sweep(str(output))
            enabled, _, lines = wide_size_table.tables([], [sweep])
            self.assertEqual(enabled, {"complex": [], "real": [128, 256]}, lines)
            # the same driver asked for the native lanes on both sides qualifies nothing
            output = Path(tmp) / "same.csv"
            with contextlib.redirect_stdout(io.StringIO()):
                bench_compare.main([str(driver), str(driver), "--backend", "native", "native", "--labels",
                                    "native4", "wide", "--operations", "all", "--samples", "3", "--kinds", "real",
                                    "--sizes", "128", "--output", str(output)])
            enabled, _, _ = wide_size_table.tables([], [wide_size_table.read_sweep(str(output))])
            self.assertEqual(enabled["real"], [])


class Arguments(unittest.TestCase):
    """list options given more than once add up; the pairs may be given once"""

    def test_lists_add_up(self):
        _, args = bench_compare.arguments(["a", "b", "--output", "o.csv", "--sizes", "96", "--sizes", "128", "256",
                                           "--kinds", "real", "--kinds", "complex", "--operations", "forward",
                                           "--operations", "setup"])
        self.assertEqual((args.sizes, args.kinds, args.operations),
                         ([96, 128, 256], ["real", "complex"], ["forward", "setup"]))

    def test_defaults(self):
        _, args = bench_compare.arguments(["a", "b", "--output", "o.csv"])
        self.assertEqual((args.sizes, args.kinds, args.operations, args.labels),
                         ([96, 320, 1024], ["real", "complex"], ["forward", "pipeline"], ["baseline", "candidate"]))

    def test_pairs_once(self):
        for option in ("--backend", "--labels"):
            with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
                bench_compare.arguments(["a", "b", "--output", "o.csv", option, "x", "y", option, "z", "w"])
        _, args = bench_compare.arguments(["a", "b", "--output", "o.csv", "--backend", "native", "native+v3"])
        self.assertEqual(args.backend, ["native", "native+v3"])


class Backends(unittest.TestCase):
    """The backend each build reports against the BACKEND request it was given."""

    def test_reports_that_match(self):
        for request, reported in [("native+v3+split0", "SSE1+v3+split2-x4"), ("w8", "SSE1-x8"),
                                  ("w8+split0", "SSE1+split1-x8"), ("native", "SSE1+pf-x4"),
                                  ("native", "SSE1+v3-x4"), ("native+no-v3", "SSE1+pf+df-x4"),
                                  ("auto", "SSE1-x8"), (None, "4xScalar-x4"), ("native", "NEON-x4"),
                                  ("native+ri", "SSE1+v3+ri-x4"), ("native+v3+no-ri", "SSE1+v3-x4"),
                                  ("auto+no-ri", "SSE1+v3-x4"), ("auto+no-ri", "SSE1-x8"),
                                  ("native+ri+split0", "SSE1+v3+ri+split1-x4"), ("auto", "SSE1+v3+ri-x4")]:
            bench_compare.check_backend(request, reported)

    def test_reports_that_do_not_match(self):
        for request, reported in [("native+v3+split0", "SSE1-x4"), ("native+v3+split0", "SSE1+split1-x4"),
                                  ("native+v3", "SSE1+pf-x4"), ("native+no-v3", "SSE1+v3-x4"),
                                  ("native+split0", "SSE1+v3-x4"), ("w8", "SSE1-x4"), ("native", "SSE1-x8"),
                                  ("w8+split0", "SSE1+split0-x8"), ("native+fast", "SSE1-x4"),
                                  ("native", "SSE1"), ("native", "SSE1-x"), (None, "-x4"),
                                  ("native+split0", "SSE1+split3-x4"), (None, "SSE1+split3-x4"),
                                  ("auto", "SSE1+split0-x4"), ("native+split0", "SSE1+splitx-x4"),
                                  ("native+v3", "SSE1+v3-x1"), ("w8", "SSE1+v3-x8"), ("auto", "SSE1+v3-x8"),
                                  (None, "SSE1+v3-x8"), ("native", "SSE1+v3-x1"),
                                  ("native+ri", "SSE1+v3-x4"), ("native+ri", "SSE1-x4"),
                                  ("native+no-ri", "SSE1+v3+ri-x4"), (None, "SSE1+ri-x4"),
                                  ("auto+no-ri", "SSE1+v3+ri-x4"), ("auto+fast", "SSE1-x4")]:
            with self.assertRaises(ValueError, msg=f"{request} {reported}"):
                bench_compare.check_backend(request, reported)

    def test_sample_checks_the_driver_output(self):
        with tempfile.TemporaryDirectory() as tmp:
            driver = Path(tmp) / "bench_fft"
            driver.write_text("#!/bin/sh\necho float,SSE1-x4,real,forward,96,0,10,0.1,100.0,0\n")
            driver.chmod(0o755)
            row = bench_compare.sample(driver, "baseline", "real", "forward", 96, 0.1, 0, "native+no-v3")
            self.assertEqual(row["backend"], "SSE1-x4")
            with self.assertRaisesRegex(ValueError, "4-lane FMA transforms"):
                bench_compare.sample(driver, "baseline", "real", "forward", 96, 0.1, 0, "native+v3")
            with self.assertRaisesRegex(ValueError, "split levels"):
                bench_compare.sample(driver, "baseline", "real", "forward", 96, 0.1, 0, "native+split0")


if __name__ == "__main__":
    unittest.main()
