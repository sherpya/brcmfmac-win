# GNU make 4.3+, MinGW-w64 GCC/binutils with DDK headers, Python 3 + pefile
ARCH ?= i386
OUT ?= build
PYTHON ?= python3
SOURCE_DATE_EPOCH ?= $(or $(shell git log -1 --format=%ct 2>/dev/null),0)
export SOURCE_DATE_EPOCH

.DEFAULT_GOAL := package
.DELETE_ON_ERROR:

ifeq ($(ARCH),all)
.PHONY: package archive xp-scan i386 amd64
package archive xp-scan: i386 amd64
i386 amd64:
	+$(MAKE) ARCH=$@ $(or $(filter package archive xp-scan,$(MAKECMDGOALS)),package)
else

ifeq ($(ARCH),i386)
TRIPLE := i686-w64-mingw32
ARCH_CFLAGS := -march=i586 -mtune=generic -fno-asynchronous-unwind-tables -D_X86_=1
ENTRY := _DriverEntry@8
MINOR := 1
NTDDI := 0x05010300
WINVER := 0x0501
TARGET := NTx86.5.1
else ifeq ($(ARCH),amd64)
TRIPLE := x86_64-w64-mingw32
ARCH_CFLAGS := -mno-red-zone -D_AMD64_=1
ENTRY := DriverEntry
MINOR := 2
NTDDI := 0x05020200
WINVER := 0x0502
TARGET := NTamd64.5.2
else
$(error ARCH must be i386, amd64 or all)
endif

CROSS ?= $(TRIPLE)-
KCC := $(CROSS)gcc
# Locate the DDK alongside the import libraries from this compiler.
DDK ?= $(realpath $(dir $(shell $(KCC) -print-file-name=libndis.a))/../include/ddk)
OBJ := $(OUT)/$(ARCH)/obj
PKG := $(OUT)/$(ARCH)/package
SYMBOLS := $(OUT)/$(ARCH)/brcmfmac.debug.sys
MAP := $(OUT)/$(ARCH)/brcmfmac.map
FIRMWARE := packaging/firmware
FW_FILES := brcmfmac43143.bin LICENCE.broadcom_bcm43xx BCM43143-NOTICE.txt
PKG_FILES := $(addprefix $(PKG)/,brcmfmac.inf brcmfmac.sys brcmfmac-win-LICENSE.txt $(FW_FILES))
ZIP := $(OUT)/$(ARCH)/brcmfmac-win-xp-$(ARCH).zip
SOURCES := miniport usb wifi
OBJECTS := $(addprefix $(OBJ)/,$(addsuffix .o,$(SOURCES)))
DDK_HDR := $(OBJ)/ddk/ndis.h

KCPPFLAGS := -DNDIS_MINIPORT_DRIVER -DNDIS51_MINIPORT -DNDIS_WDM=1 \
	-D_WIN32_WINNT=$(WINVER) -DNTDDI_VERSION=$(NTDDI) -DNTDDI_WINVISTA=NTDDI_VISTA \
	-isystem $(OBJ)/ddk -isystem $(DDK)
KCFLAGS := -std=gnu11 -O2 -g -Wall -Wextra -Werror=implicit-function-declaration \
	-Werror=incompatible-pointer-types -Werror=pointer-to-int-cast -Werror=int-to-pointer-cast \
	-ffreestanding -fno-builtin -fno-common -fno-strict-aliasing -fno-stack-protector \
	-mgeneral-regs-only -ffile-prefix-map=$(abspath .)=. \
	-fdebug-prefix-map=$(OBJ)/ddk=mingw-ddk $(ARCH_CFLAGS)
KLDFLAGS := -nostdlib -Wl,--subsystem,native:5.$(MINOR),--major-os-version,5,--minor-os-version,$(MINOR) \
	-Wl,--wdmdriver,--enable-reloc-section,--entry,$(ENTRY),--image-base,0x10000 \
	-Wl,--section-alignment,0x1000,--file-alignment,0x200,--insert-timestamp,--fatal-warnings

ifeq ($(ARCH),i386)
NDIS_COMPAT := $(OBJ)/libndis-cdecl.a
$(NDIS_COMPAT): tools/ndis-i386.def Makefile | $(OBJ)
	cd "$(OBJ)" && $(CROSS)dlltool --deterministic-libraries -d "$(abspath $<)" -l "$(@F)"
endif

.PHONY: package archive FORCE
archive: $(ZIP)
$(ZIP): $(PKG_FILES) tools/archive-package.py Makefile $(OBJ)/epoch | package
	$(PYTHON) tools/archive-package.py "$@" $(PKG_FILES)

package: $(PKG_FILES) $(MAP)
	cd "$(PKG)" && sha256sum --check "$(abspath $(FIRMWARE)/SHA256SUMS)"
	$(PYTHON) tools/check-driver.py "$(PKG)/brcmfmac.sys" "$(ARCH)"

$(OBJ) $(PKG) $(OBJ)/ddk:
	mkdir -p "$@"

$(OBJ)/epoch: FORCE | $(OBJ)
	@echo "$(SOURCE_DATE_EPOCH)" | cmp -s - "$@" || echo "$(SOURCE_DATE_EPOCH)" > "$@"

$(DDK_HDR): tools/mingw-ndis.py $(DDK)/ndis.h $(DDK)/../ntddndis.h | $(OBJ)/ddk
	$(PYTHON) $< "$(DDK)" "$@"

$(OBJ)/%.o: src/%.c $(DDK_HDR) Makefile | $(OBJ)
	$(KCC) $(KCPPFLAGS) $(KCFLAGS) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c "$<" -o "$@"

$(OBJ)/version.o: packaging/brcmfmac.rc Makefile $(OBJ)/epoch | $(OBJ)
	$(CROSS)windres -i "$<" -o "$@"

$(SYMBOLS) $(MAP) &: $(OBJECTS) $(NDIS_COMPAT) $(OBJ)/version.o $(OBJ)/epoch Makefile
	# PE ld sorts .idata by archive path. Use the same relative shim name in every OUT.
	cd "$(OBJ)" && $(KCC) $(KLDFLAGS) -Wl,-Map,"$(abspath $(MAP))" \
		-o "$(abspath $(SYMBOLS))" $(notdir $(OBJECTS)) version.o \
		$(notdir $(NDIS_COMPAT)) -lndis -lusbd -lntoskrnl -lhal -lgcc

$(PKG)/brcmfmac.sys: $(SYMBOLS) | $(PKG)
	$(CROSS)objcopy --strip-all "$<" "$@"

$(PKG)/brcmfmac.inf: packaging/brcmfmac.inf.in Makefile | $(PKG)
	sed -e 's/@TARGET@/$(TARGET)/g' -e 's/$$/\r/' "$<" > "$@"

$(PKG)/brcmfmac-win-LICENSE.txt: LICENSE | $(PKG)
	cp "$<" "$@"

$(addprefix $(PKG)/,$(FW_FILES)): $(PKG)/%: $(FIRMWARE)/% | $(PKG)
	cp "$<" "$@"

.PHONY: xp-scan
xp-scan: $(OUT)/$(ARCH)/xp-scan.exe

$(OUT)/$(ARCH)/xp-scan.exe: tests/xp-scan.c Makefile $(OBJ)/epoch
	$(KCC) -std=gnu11 -Wall -Wextra -Os -s -D_WIN32_WINNT=$(WINVER) -DWINVER=$(WINVER) \
		-Wl,--subsystem,console:5.$(MINOR),--major-os-version,5,--minor-os-version,$(MINOR),--insert-timestamp \
		"$<" -lsetupapi -ladvapi32 -o "$@"

ifeq ($(ARCH),amd64)
WINE ?= wine64
.PHONY: test-wifi
test-wifi: $(OBJ)/wifi-replay.exe
	WINEDEBUG=-all $(WINE) "$<"

$(OBJ)/wifi-replay.exe: tests/wifi-replay.c src/wifi.c src/wifi.h src/usb.h src/fwproto.h $(DDK_HDR) Makefile
	$(KCC) $(KCPPFLAGS) -std=gnu11 -O2 -Wall -Wextra -D_AMD64_=1 \
		-mnop-fun-dllimport -iquote src "$<" -o "$@"
endif

-include $(OBJECTS:.o=.d)
endif
