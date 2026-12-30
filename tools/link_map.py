# SPDX-License-Identifier: GPL-2.0-or-later
# Copyright (C) 2026 by arancormonk <180709949+arancormonk@users.noreply.github.com>
"""Check, from their linker maps, where a bench_fft layout family put its code.

A family (benchmarks/CMakeLists.txt, PFFFT_BENCH_PADS=ON) is bench_fft and the
bench_fft-padN variants, which link an N-byte pad object between the driver
and the library. The manifest bench_fft-pads.txt beside bench_fft names the
library archive, the directory the linker ran in and, per executable, its
pad, path, map and objects.

check_family() accepts a family only if, in each executable, every code
section (SHF_EXECINSTR) of the driver objects and of the archive's members is
in the map; in every variant the driver's code lies before the pad and the
library's after it, the library's code moved by one shift against bench_fft
and the driver's not at all; the variants have the plain build's GNU property
notes; and the shifts of the family are distinct. Each map must agree with its
executable (same code sections, reaching the end of each code section), and
neither may be older than the archive and objects it linked. Every executable
must hold the stamp of the tree's last configure (STAMP, compiled into the
driver). An archive member the linker did not extract may be absent (the
family must agree). Code that the linker folded or dropped fails, so links
with identical-code folding are refused; the one exception is a COMDAT group
copy discarded because the link keeps another copy of that group.
GNU ld, gold, lld and mold maps are read; a map line about the driver, the pad
or the library that is not understood fails the check.

The check trusts that the executables and maps are the ones the build wrote:
it does not detect an executable or map copied or edited by hand.
"""

import collections
import os
import re
import struct

MANIFEST = "bench_fft-pads.txt"
FAMILY = 8  # bench_fft and seven variants (benchmarks/CMakeLists.txt)
PAD_START, PAD_END = "pffft_bench_pad_start", "pffft_bench_pad_end"
STAMP = "pffft_bench_layout_stamp"
SHF_ALLOC, SHF_EXECINSTR, SHT_SYMTAB, SHT_NOBITS, SHT_GROUP = 0x2, 0x4, 2, 8, 17

# A record of a linker map: one input section, or a fill (path None), in its output section.
Record = collections.namedtuple("Record", "section address size path member output")
# group: the signature of the section group (COMDAT) the section belongs to, or None.
Section = collections.namedtuple("Section", "name flags address size kind offset group")
Executable = collections.namedtuple("Executable", "pad path map objects")
Layout = collections.namedtuple("Layout", "pad path code_shift moved main")

GNU_MARKERS = ("Linker script and memory map", "Memory map")  # GNU ld, gold
GNU_FOOTERS = ("Cross Reference Table",)  # GNU ld --cref
TABLE_FOOTERS = ("Cross Reference Table",)  # lld --cref, after a blank line
TABLE_HEADERS = {("VMA", "LMA", "Size", "Align", "Out", "In", "Symbol"): "lld",
                 ("VMA", "Size", "Align", "Out", "In", "Symbol"): "mold"}
HEX = r"(?:0x)?[0-9a-fA-F]+"
GNU_RECORD = re.compile(r" ([^\s*]\S*)\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)\s+(\S.*?)\s*")
GNU_WRAPPED = re.compile(r"\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)\s+(\S.*?)\s*")
GNU_OUTPUT = re.compile(r"([^\s*]\S*)\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)(?:\s.*)?")
GNU_FILL = re.compile(r" (?:\*fill\*|\*\* (?:zero )?fill)\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)\s*")
GNU_OUTPUT_WRAPPED = re.compile(r"\s+0x([0-9a-fA-F]+)\s+0x([0-9a-fA-F]+)\s*")
TABLE_INPUT = re.compile(r"(.*):\(([^()]*)\)")
MEMBER = re.compile(r"(.*)\(([^()]+)\)")


# ELF and ar readers: only what the check needs.

def elf_sections(data, path):
    """([Section], {symbol name: [values]}) of an ELF file's section headers and symbol table."""
    if data[:4] != b"\x7fELF" or data[4] not in (1, 2) or data[5] not in (1, 2):
        raise ValueError(f"{path}: not an ELF file")
    wide, order = data[4] == 2, "<" if data[5] == 1 else ">"
    if wide:
        shoff, = struct.unpack_from(order + "Q", data, 0x28)
        shentsize, shnum, shstrndx = struct.unpack_from(order + "3H", data, 0x3A)
        header, symbol = order + "2I4Q2I2Q", order + "I2BH2Q"
    else:
        shoff, = struct.unpack_from(order + "I", data, 0x20)
        shentsize, shnum, shstrndx = struct.unpack_from(order + "3H", data, 0x2E)
        header, symbol = order + "10I", order + "3I2BH"
    try:
        raw = [struct.unpack_from(header, data, shoff + i * shentsize) for i in range(shnum)]
        names = raw[shstrndx]
    except (struct.error, IndexError):
        raise ValueError(f"{path}: truncated ELF section headers") from None

    def string(table, offset):
        start = table[4] + offset
        return data[start:data.index(b"\0", start)].decode("utf-8", "replace")

    symbols, by_index = collections.defaultdict(list), {}
    for number, h in enumerate(raw):
        if h[1] == SHT_SYMTAB:
            strings, size, entry = raw[h[6]], h[5], struct.calcsize(symbol)
            by_index[number] = []
            for i in range(size // entry):
                fields = struct.unpack_from(symbol, data, h[4] + i * entry)
                name = string(strings, fields[0]) if fields[0] else ""
                by_index[number].append(name)
                if name:
                    symbols[name].append(fields[4] if wide else fields[1])
    groups = {}
    for h in raw:
        if h[1] == SHT_GROUP:
            words = struct.unpack_from(f"{order}{h[5] // 4}I", data, h[4])
            for member in words[1:]:
                groups[member] = by_index[h[6]][h[7]]
    sections = [Section(string(names, h[0]), h[2], h[3], h[5], h[1], h[4], groups.get(number))
                for number, h in enumerate(raw)]
    return sections, symbols


def archive_members(data, path):
    """{member name: bytes} of a GNU ar archive."""
    if data[:8] != b"!<arch>\n":
        raise ValueError(f"{path}: not a GNU ar archive")
    members, long_names, offset = {}, b"", 8
    while offset < len(data):
        header = data[offset:offset + 60]
        if len(header) != 60 or header[58:60] != b"`\n":
            raise ValueError(f"{path}: damaged archive")
        name, size = header[:16].decode().rstrip(), int(header[48:58])
        body = data[offset + 60:offset + 60 + size]
        offset += 60 + size + size % 2
        if name in ("/", "/SYM64/"):
            continue
        if name == "//":
            long_names = body
            continue
        if re.fullmatch(r"/\d+", name):
            start = int(name[1:])
            name = long_names[start:long_names.index(b"/\n", start)].decode()
        elif name.endswith("/"):
            name = name[:-1]
        else:
            raise ValueError(f"{path}: member name {name!r} not in GNU format")
        if name in members:
            raise ValueError(f"{path}: two members named {name}")
        members[name] = body
    return members


def code_sections(sections):
    """Counter of (name, size, group signature or None) of the non-empty code sections of an object."""
    return collections.Counter((s.name, s.size, s.group) for s in sections
                               if s.flags & SHF_EXECINSTR and s.size)


# Map parsers: input-section records and output sections.

def parse_map(text, path, names=()):
    """([Record] in map order, {output section: [(address, size)]}) of a GNU ld, gold, lld or
    mold map.

    In lld and mold maps every line must parse. In GNU ld and gold maps, the
    lines after the memory-map marker that are neither input sections nor
    output sections are linker script text, fills and symbols; such a line
    fails if it contains one of `names`, the file names of the driver, the pad
    and the library."""
    lines = text.splitlines()
    if lines and tuple(lines[0].split()) in TABLE_HEADERS:
        return parse_table(lines, path)
    for start, line in enumerate(lines):
        if line in GNU_MARKERS:
            return parse_gnu(lines, start + 1, path, names)
    raise ValueError(f"{path}: not a GNU ld, gold, lld or mold map")


def parse_table(lines, path):
    header = lines[0]
    kind = TABLE_HEADERS[tuple(header.split())]
    numbers = len(header.split()) - 3
    out, inside, symbol = (header.index(" " + name) + 1 for name in ("Out", "In", "Symbol"))
    row = re.compile(r"\s*" + r"\s+".join([f"({HEX})"] * numbers) + r" ( *)(\S.*)")
    records, outputs, current = [], collections.defaultdict(list), None
    for number, line in enumerate(lines[1:], 2):
        if not line.strip() and [x for x in lines[number:] if x.strip()][:1] == list(TABLE_FOOTERS):
            break  # lld --cref
        match = row.fullmatch(line)
        column = match.start(numbers + 2) if match else None
        entry = TABLE_INPUT.fullmatch(match[numbers + 2]) if match else None
        if column is not None:
            address = int(match[1], 16)
            # lld prints sizes in hex, mold in decimal.
            size = int(match[3], 16) if kind == "lld" else int(match[2], 10)
        if column == out:
            current = match[numbers + 2]
            outputs[current].append((address, size))
        elif column == inside and entry:
            records.append(record(entry[2], address, size, entry[1], current))
        elif column != symbol:
            raise ValueError(f"{path}:{number}: {kind} map line not understood")
    return records, outputs


def parse_gnu(lines, first, path, names):
    records, outputs, current = [], collections.defaultdict(list), None
    pending = None  # a section name that GNU ld or gold wrapped: (level, name)
    for number in range(first, len(lines)):
        line = lines[number]
        if line in GNU_FOOTERS:
            break
        if pending and pending[0] == "in" and GNU_WRAPPED.fullmatch(line):
            match = GNU_WRAPPED.fullmatch(line)
            records.append(record(pending[1], int(match[1], 16), int(match[2], 16), match[3], current))
        elif pending and pending[0] == "out" and GNU_OUTPUT_WRAPPED.fullmatch(line):
            match = GNU_OUTPUT_WRAPPED.fullmatch(line)
            outputs[pending[1]].append((int(match[1], 16), int(match[2], 16)))
        elif GNU_RECORD.fullmatch(line):
            match = GNU_RECORD.fullmatch(line)
            records.append(record(match[1], int(match[2], 16), int(match[3], 16), match[4], current))
        elif GNU_FILL.fullmatch(line):
            match = GNU_FILL.fullmatch(line)
            records.append(Record("*fill*", int(match[1], 16), int(match[2], 16), None, None, current))
        elif GNU_OUTPUT.fullmatch(line):
            match = GNU_OUTPUT.fullmatch(line)
            current = match[1]
            outputs[current].append((int(match[2], 16), int(match[3], 16)))
        elif any(name in line for name in names) and not re.fullmatch(r"LOAD \S.*", line):
            raise ValueError(f"{path}:{number + 1}: map line not understood")
        if re.fullmatch(r" [^\s*]\S*", line):
            pending = ("in", line.strip())
        elif re.fullmatch(r"[^\s*]\S*", line):
            pending, current = ("out", line), line
        else:
            pending = None
    return records, outputs


def record(section, address, size, file, output):
    member = MEMBER.fullmatch(file)
    if member:
        return Record(section, address, size, member[1], member[2], output)
    return Record(section, address, size, file, None, output)


# The check.

def read_manifest(path):
    """(archive, link directory, stamp, [Executable]) from a bench_fft-pads.txt."""
    archive = link_dir = stamp = None
    executables = []
    with open(path, encoding="utf-8") as stream:
        for number, line in enumerate(stream.read().splitlines(), 1):
            fields = line.split("\t")
            if fields[0] == "archive" and len(fields) == 2 and archive is None:
                archive = fields[1]
            elif fields[0] == "linkdir" and len(fields) == 2 and link_dir is None:
                link_dir = fields[1]
            elif fields[0] == "stamp" and len(fields) == 2 and stamp is None:
                stamp = fields[1]
            elif fields[0] == "exe" and len(fields) >= 5 and fields[1].isdigit() and all(fields[2:]):
                executables.append(Executable(int(fields[1]), fields[2], fields[3], tuple(fields[4:])))
            else:
                raise ValueError(f"{path}:{number}: not a manifest line")
    pads = [e.pad for e in executables]
    if None in (archive, link_dir, stamp) or len(pads) != FAMILY or pads[0] != 0:
        raise ValueError(f"{path}: not a manifest of {FAMILY} executables, the first with pad 0")
    if len(set(pads)) != len(pads):
        raise ValueError(f"{path}: a pad listed twice")
    return archive, link_dir, stamp, executables


class Family:
    """The files of one family, each read once."""

    def __init__(self, executable):
        manifest = os.path.join(os.path.dirname(executable), MANIFEST)
        if not os.path.isfile(manifest):
            raise ValueError(f"{executable}: no {MANIFEST} beside it (configure with -DPFFFT_BENCH_PADS=ON)")
        archive, self.link_dir, self.stamp, self.executables = read_manifest(manifest)
        if os.path.realpath(self.executables[0].path) != os.path.realpath(executable):
            raise ValueError(f"{manifest}: describes {self.executables[0].path}, not {executable}")
        self.archive = os.path.realpath(archive)
        self.members = {name: code_sections(elf_sections(data, f"{archive}({name})")[0])
                        for name, data in archive_members(self.load(self.archive), archive).items()}
        self.objects = {}

    def load(self, path):
        try:
            with open(path, "rb") as stream:
                return stream.read()
        except OSError as error:
            raise ValueError(f"cannot read {path} ({error.strerror or error})") from None

    def resolve(self, path):
        return os.path.realpath(os.path.join(self.link_dir, path))

    def code_of(self, path):
        if path not in self.objects:
            self.objects[path] = code_sections(elf_sections(self.load(path), path)[0])
        return self.objects[path]

    def groups_of(self, path, member):
        """{(section, size): group signature} of another input (crt files, system
        libraries), or {} if it cannot be read as ELF."""
        key = (path, member)
        if key not in self.objects:
            try:
                data = self.load(path)
                data = archive_members(data, path)[member] if member else data
                found = elf_sections(data, path)[0]
            except (ValueError, KeyError):
                found = []
            self.objects[key] = {(s.name, s.size): s.group for s in found if s.group}
        return self.objects[key]


def stamp_of(image, sections, symbols, path):
    """The configure stamp compiled into an executable (benchmarks/CMakeLists.txt)."""
    values = symbols.get(STAMP, [])
    holder = [s for s in sections if len(values) == 1 and s.kind != SHT_NOBITS and s.flags & SHF_ALLOC
              and s.address <= values[0] < s.address + s.size]
    if not holder:
        raise ValueError(f"{path}: no {STAMP} (not built by this tree's configuration)")
    start = holder[0].offset + values[0] - holder[0].address
    return image[start:image.index(b"\0", start)].decode("utf-8", "replace")


def check_executable(family, executable, driver, pad, names):
    """Classify one executable's map: {role: [Record]} for 'driver', 'pad', 'library' and
    'other' (code records only), plus 'sections' and 'symbols' of the executable."""
    image = family.load(executable.path)
    sections, symbols = elf_sections(image, executable.path)
    if not os.path.isfile(executable.map):
        # Ninja relinks for a missing map (a declared byproduct); Makefiles do not.
        raise ValueError(f"{executable.path}: its linker map is missing (build again; with Makefiles, "
                         "remove the executable first)")
    text = family.load(executable.map).decode("utf-8", "replace")
    records, outputs = parse_map(text, executable.map, names)
    if stamp_of(image, sections, symbols, executable.path) != family.stamp:
        raise ValueError(f"{executable.path}: built before the tree was last configured (build it again)")
    inputs = [family.archive] + sorted(driver | pad)
    built = min(os.stat(executable.path).st_mtime_ns, os.stat(executable.map).st_mtime_ns)
    if any(os.stat(p).st_mtime_ns > built for p in inputs):
        raise ValueError(f"{executable.path}: older than the library or its objects (rebuild it)")
    code_out = [s for s in sections if s.flags & SHF_ALLOC and s.flags & SHF_EXECINSTR and s.size]
    code_names = {s.name for s in code_out}
    roles = collections.defaultdict(list)
    found = collections.defaultdict(collections.Counter)
    for r in records:
        if r.path is None:
            continue  # a fill
        resolved = family.resolve(r.path)
        if resolved == family.archive and r.member in family.members:
            role, key, code = "library", (resolved, r.member), family.members[r.member]
        elif resolved in driver and r.member is None:
            role, key, code = "driver", (resolved,), family.code_of(resolved)
        elif resolved in pad and r.member is None:
            role, key, code = "pad", (resolved,), family.code_of(resolved)
        elif os.path.basename(r.path) in names or resolved == family.archive:
            raise ValueError(f"{executable.map}: input {r.path} is not part of {executable.path}")
        else:
            if r.size and r.output in code_names:
                roles["other"].append(r)
            continue
        if not r.size:
            continue
        kind = next((k for k in code if k[:2] == (r.section, r.size)), None)
        if kind:
            roles[role].append(r)
            found[key][kind] += 1
        elif any(name == r.section for name, _, _ in code):
            raise ValueError(f"{executable.map}: {r.path} {r.section} has another size than in its object")
    # An archive member the linker did not extract has no record at all; one it
    # did must have all its code in the map. (Across the family, the library's
    # code records must match, so a member cannot be linked in one build only.)
    # The one exception: a COMDAT group copy the linker discarded because the
    # link keeps another copy of that group. Folded or dropped code fails.
    linked = {r.member for r in records if r.path and family.resolve(r.path) == family.archive}
    expected = {(family.archive, m): c for m, c in family.members.items() if c and m in linked}
    expected.update({(p,): family.code_of(p) for p in driver | pad})
    # {group signature: the inputs whose copy of the group the link kept}
    kept = collections.defaultdict(set)
    for key, counts in found.items():
        for k in counts:
            kept[k[2]].add(key)
    if any(k[2] and found[key][k] < n for key, code in expected.items() for k, n in code.items()):
        for r in roles["other"]:
            other = (family.resolve(r.path), r.member)
            kept[family.groups_of(*other).get((r.section, r.size))].add(other)

    def excused(key, k):
        # A discarded COMDAT copy, whose group the link keeps from another input.
        # An empty signature (a section symbol) names no group: no excuse.
        return bool(k[2]) and bool(kept[k[2]] - {key})
    for key, code in expected.items():
        missing = {k for k, n in code.items() if found[key][k] < n and not excused(key, k)}
        if missing or any(n > code[k] for k, n in found[key].items()):
            what = f"{key[0]}({key[1]})" if len(key) == 2 else key[0]
            raise ValueError(f"{executable.map}: not all code of {what} is in the map "
                             "(folded, dropped, or the map is cut off)")
    for s in code_out:
        if (s.address, s.size) not in outputs.get(s.name, ()):
            raise ValueError(f"{executable.map}: not the map of {executable.path} ({s.name} differs)")
    for r in roles["driver"] + roles["pad"] + roles["library"]:
        if not any(r.output == s.name and s.address <= r.address and r.address + r.size <= s.address + s.size
                   for s in code_out):
            raise ValueError(f"{executable.map}: {r.section} of {r.path} is not in the executable's code")
    # The map must reach the end of each code section that holds our code
    # (input sections and fills of that output section): a map cut off there
    # could leave out whole archive members.
    for s in code_out:
        ours = [r for r in roles["driver"] + roles["library"] if r.output == s.name]
        ends = [r.address + r.size for r in records if r.output == s.name]
        if ours and max(ends) != s.address + s.size:
            raise ValueError(f"{executable.map}: does not reach the end of {s.name} (cut off?)")
    mains = symbols.get("main", [])
    if len(mains) != 1 or not any(r.address <= mains[0] < r.address + r.size for r in roles["driver"]):
        raise ValueError(f"{executable.path}: expected one main, in the driver")
    roles["main"] = mains[0]
    roles["sections"] = sections
    roles["properties"] = b"".join(image[s.offset:s.offset + s.size] for s in sections
                                   if s.name == ".note.gnu.property" and s.kind != SHT_NOBITS)
    return roles, symbols


def check_placement(executable, roles, symbols):
    driver_end = max(r.address + r.size for r in roles["driver"])
    library_start = min(r.address for r in roles["library"])
    if executable.pad == 0:
        if PAD_START in symbols or PAD_END in symbols:
            raise ValueError(f"{executable.path}: the plain build has a pad")
        if driver_end > library_start:
            raise ValueError(f"{executable.path}: library code before the driver's end")
        return
    if len(roles["pad"]) != 1:
        raise ValueError(f"{executable.path}: expected one pad section, found {len(roles['pad'])}")
    pad = roles["pad"][0]
    if (pad.size != executable.pad or symbols.get(PAD_START) != [pad.address]
            or symbols.get(PAD_END) != [pad.address + pad.size]):
        raise ValueError(f"{executable.path}: the pad is not {executable.pad} bytes "
                         f"from {PAD_START} to {PAD_END}")
    if driver_end > pad.address:
        raise ValueError(f"{executable.path}: driver code after the pad")
    if library_start < pad.address + pad.size:
        raise ValueError(f"{executable.path}: library code before the pad")


def file_name(r):
    return os.path.basename(r.path)


def unplaced(records, resolve):
    """Counter of the records without their addresses, by resolved input file."""
    return collections.Counter((r.section, r.size, resolve(r.path), r.member) for r in records)


def keyed(records, file):
    """{(file, section, size, k): address}: the k-th section of that name and size in that file."""
    seen = collections.Counter()
    out = {}
    for r in records:
        key = (file(r), r.section, r.size)
        seen[key] += 1
        out[key + (seen[key],)] = r.address
    return out


def shifts(plain, variant, file, what):
    """The set of address changes of matching records; ValueError unless both have the same."""
    a, b = keyed(plain, file), keyed(variant, file)
    if a.keys() != b.keys():
        raise ValueError(f"{what} differs from the plain build's")
    return {b[k] - a[k] for k in a}


# GNU ld's name for the code it makes itself: veneers, and the stubs of
# workarounds for CPU errata such as the Cortex-A53 erratum 843419 one,
# which GCC asks for by default on some AArch64 distributions.
LINKER_STUBS = "linker stubs"


def is_stub(family, r):
    """Whether a record is code GNU ld made itself (memberless "linker stubs"
    with no input file of that name in the link directory), not an archive
    member or an object file of that name."""
    return r.path == LINKER_STUBS and r.member is None and not os.path.exists(family.resolve(r.path))


def stub_note(family, *roles, changed=False):
    """A sentence for an error, if one of these maps lists linker stubs (with
    changed, only if the stubs differ between them), else ''."""
    stubs = [collections.Counter((r.section, r.size) for r in role["other"] if is_stub(family, r)) for role in roles]
    if not any(stubs) or (changed and all(s == stubs[0] for s in stubs)):
        return ""
    return ("; the linker added stubs (such as AArch64 Cortex-A53 erratum 843419 veneers), which depend on "
            "where the code lies and change between pads: such a toolchain cannot run --pads (see docs/benchmarking.md)")


def check_family(executable):
    """[Layout] of the family whose plain executable is `executable`, pad 0 first."""
    family = Family(executable)
    first = family.executables[0]
    plain_driver = {family.resolve(o) for o in first.objects}
    driver_names = {os.path.basename(o) for o in plain_driver}
    if len(driver_names) != len(plain_driver):
        raise ValueError(f"{executable}: two driver objects with one file name")
    pad_names = set()
    for e in family.executables[1:]:
        pad_names |= {os.path.basename(o) for o in e.objects if os.path.basename(o) not in driver_names}
    names = {os.path.basename(family.archive)} | driver_names | pad_names
    layouts, plain = [], None
    for e in family.executables:
        objects = {family.resolve(o) for o in e.objects}
        driver = {o for o in objects if os.path.basename(o) in driver_names}
        if driver != plain_driver:
            raise ValueError(f"{e.path}: does not link the driver object of {first.path}")
        pad = objects - driver
        if len(driver) != len(plain_driver) or len(pad) != (1 if e.pad else 0) or len(objects) != len(e.objects):
            raise ValueError(f"{e.path}: expected the driver objects and {'one' if e.pad else 'no'} pad object")
        roles, symbols = check_executable(family, e, driver, pad, names)
        check_placement(e, roles, symbols)
        if plain is None:
            plain = roles
            layouts.append(Layout(0, e.path, 0, (), roles["main"]))
            continue
        # First: different notes also change the PLT and so the layout.
        if roles["properties"] != plain["properties"]:
            raise ValueError(f"{e.path}: other GNU property notes than the plain build "
                             "(such as the -fcf-protection features)")
        code = shifts(plain["library"], roles["library"], lambda r: r.member, f"{e.path}: the library's code")
        if len(code) != 1:
            raise ValueError(f"{e.path}: the library's code moved by {sorted(code)}, not by one amount"
                             + stub_note(family, plain, roles))
        if shifts(plain["driver"], roles["driver"], file_name, f"{e.path}: the driver's code") != {0}:
            raise ValueError(f"{e.path}: the driver's code moved")
        if unplaced(plain["other"], family.resolve) != unplaced(roles["other"], family.resolve):
            raise ValueError(f"{e.path}: other code than in the plain build"
                             + stub_note(family, plain, roles, changed=True))
        if roles["main"] != plain["main"]:
            raise ValueError(f"{e.path}: main moved")
        before = {s.name: s.address for s in plain["sections"] if s.flags & SHF_ALLOC and s.size}
        moved = tuple((s.name, s.address - before[s.name]) for s in roles["sections"]
                      if s.flags & SHF_ALLOC and not s.flags & SHF_EXECINSTR and s.size
                      and s.name in before and s.address != before[s.name])
        layouts.append(Layout(e.pad, e.path, code.pop(), moved, roles["main"]))
    codes = [layout.code_shift for layout in layouts]
    if len(set(codes)) != len(codes):
        raise ValueError(f"{executable}: two pads give the same code shift ({codes})")
    return layouts
