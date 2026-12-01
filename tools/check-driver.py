#!/usr/bin/env python3
# SPDX-License-Identifier: ISC
"""Check the XP miniport image before it enters the installation package."""

import os
import sys
from pathlib import Path

import pefile

path = Path(sys.argv[1])
arch = sys.argv[2]
machine, magic, version = {
    "i386": (0x14C, 0x10B, (5, 1)),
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
    "XP subsystem version": (opt.MajorSubsystemVersion, opt.MinorSubsystemVersion) == version,
    "XP OS version": (opt.MajorOperatingSystemVersion, opt.MinorOperatingSystemVersion) == version,
    "entry point": opt.AddressOfEntryPoint != 0,
    "relocation table": opt.DATA_DIRECTORY[5].Size != 0,
    "kernel imports": "ndis.sys" in libraries and libraries <= allowed_imports,
    "PE checksum": opt.CheckSum == pe.generate_checksum(),
    "reproducible timestamp": coff.TimeDateStamp == int(os.environ["SOURCE_DATE_EPOCH"]),
}
for label, valid in checks.items():
    if not valid:
        sys.exit(f"{path}: failed {label} check (imports: {', '.join(sorted(libraries))})")
print(f"{path}: valid native XP {arch} image, imports {', '.join(sorted(libraries))}")
