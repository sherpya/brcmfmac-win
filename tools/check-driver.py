#!/usr/bin/env python3
# SPDX-License-Identifier: ISC
"""Check the legacy miniport image before it enters the installation package."""

import os
import sys
from pathlib import Path

import pefile

path = Path(sys.argv[1])
arch = sys.argv[2]
target = sys.argv[3] if len(sys.argv) > 3 else "xp"
if target not in {"xp", "win2k"} or (target == "win2k" and arch != "i386"):
    sys.exit(f"unsupported driver target: {target} {arch}")
machine, magic, version = {
    "i386": (0x14C, 0x10B, (5, 0)),
    "amd64": (0x8664, 0x20B, (5, 2)),
}[arch]

pe = pefile.PE(str(path))
coff = pe.FILE_HEADER
opt = pe.OPTIONAL_HEADER
libraries = {i.dll.decode("ascii").lower() for i in pe.DIRECTORY_ENTRY_IMPORT}
allowed_imports = {"ntoskrnl.exe", "hal.dll", "ndis.sys", "usbd.sys"}
checks = {
    "architecture": (coff.Machine, opt.Magic) == (machine, magic),
    "executable image": coff.Characteristics & 2 and not coff.Characteristics & 0x2000,
    "native subsystem": opt.Subsystem == 1,
    "PE subsystem version": (opt.MajorSubsystemVersion, opt.MinorSubsystemVersion) == version,
    "PE OS version": (opt.MajorOperatingSystemVersion, opt.MinorOperatingSystemVersion) == version,
    "entry point": opt.AddressOfEntryPoint != 0,
    "relocation table": opt.DATA_DIRECTORY[5].Size != 0,
    "kernel imports": "ndis.sys" in libraries and libraries <= allowed_imports,
    "PE checksum": opt.CheckSum == pe.generate_checksum(),
    "reproducible timestamp": coff.TimeDateStamp == int(os.environ["SOURCE_DATE_EPOCH"]),
}
for label, valid in checks.items():
    if not valid:
        sys.exit(f"{path}: failed {label} check (imports: {', '.join(sorted(libraries))})")
if arch == "i386":
    allowed = set(Path(__file__).with_name("win2k-sp4-imports.txt").read_text().splitlines())
    for module in pe.DIRECTORY_ENTRY_IMPORT:
        for symbol in module.imports:
            name = symbol.name.decode("ascii") if symbol.name else f"#{symbol.ordinal}"
            entry = f"{module.dll.decode('ascii').lower()} {name}"
            if entry not in allowed:
                sys.exit(f"{path}: import outside verified SP4 exports: {entry}")
print(f"{path}: valid native {target} {arch} image, imports {', '.join(sorted(libraries))}")
