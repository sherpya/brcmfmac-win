# GNU make 4.3+, MinGW-w64 GCC/binutils with DDK headers, Python 3 + pefile
ARCH ?= i386
TARGET_OS ?= xp
ifeq ($(TARGET_OS),win2k)
ifneq ($(ARCH),i386)
$(error Windows 2000 supports ARCH=i386)
endif
else ifneq ($(TARGET_OS),xp)
$(error TARGET_OS must be xp or win2k)
endif
OUT ?= build
PYTHON ?= python3
SOURCE_DATE_EPOCH ?= $(or $(shell git log -1 --format=%ct 2>/dev/null),0)
export SOURCE_DATE_EPOCH

.DEFAULT_GOAL := package
.DELETE_ON_ERROR:

ifeq ($(ARCH),all)
PKG := $(OUT)/package
PKG_FILES := $(addprefix $(PKG)/,brcmfmac.inf brcmfmac.sys brcmfmac64.sys brcmfmac43143.bin LICENSES.txt)
.PHONY: package archive xp-scan i386 amd64
package: i386 amd64 $(PKG)/brcmfmac.inf
	cp "$(OUT)/i386/package/brcmfmac.sys" "$(OUT)/amd64/package/brcmfmac64.sys" \
		"$(OUT)/i386/package/brcmfmac43143.bin" "$(OUT)/i386/package/LICENSES.txt" "$(PKG)/"
archive: package
	$(PYTHON) tools/archive-package.py "$(OUT)/brcmfmac-win-2000-xp.zip" $(PKG_FILES)
xp-scan: i386 amd64
i386 amd64:
	+$(MAKE) ARCH=$@ $(or $(filter package archive xp-scan,$(MAKECMDGOALS)),package)
$(PKG):
	mkdir -p "$@"
else

ifeq ($(ARCH),i386)
TRIPLE := i686-w64-mingw32
ARCH_CFLAGS := -march=i586 -mtune=generic -fno-asynchronous-unwind-tables -D_X86_=1
ENTRY := _DriverEntry@8
MINOR := 0
SCAN_MINOR := 1
NTDDI := 0x05010300
WINVER := 0x0501
DRIVER := brcmfmac.sys
else ifeq ($(ARCH),amd64)
TRIPLE := x86_64-w64-mingw32
ARCH_CFLAGS := -mno-red-zone -D_AMD64_=1
ENTRY := DriverEntry
MINOR := 2
SCAN_MINOR := 2
NTDDI := 0x05020200
WINVER := 0x0502
DRIVER := brcmfmac64.sys
else
$(error ARCH must be i386, amd64 or all)
endif

SCAN_WINVER := $(WINVER)
BUILD := $(OUT)/$(ARCH)
ifeq ($(TARGET_OS),win2k)
SCAN_MINOR := 0
SCAN_WINVER := 0x0500
BUILD := $(OUT)/win2k/i386
endif

CROSS ?= $(TRIPLE)-
KCC := $(CROSS)gcc
# Locate the DDK alongside the import libraries from this compiler.
DDK ?= $(realpath $(dir $(shell $(KCC) -print-file-name=libndis.a))/../include/ddk)
OBJ := $(BUILD)/obj
PKG := $(BUILD)/package
SYMBOLS := $(BUILD)/brcmfmac.debug.sys
MAP := $(BUILD)/brcmfmac.map
FIRMWARE := packaging/firmware
NOTICE_SOURCES := LICENSE $(FIRMWARE)/BCM43143-NOTICE.txt $(FIRMWARE)/LICENCE.broadcom_bcm43xx
PKG_FILES := $(addprefix $(PKG)/,brcmfmac.inf $(DRIVER) brcmfmac43143.bin LICENSES.txt)
ZIP := $(BUILD)/brcmfmac-win-$(TARGET_OS)-$(ARCH).zip
SOURCES := miniport usb wifi
OBJECTS := $(addprefix $(OBJ)/,$(addsuffix .o,$(SOURCES)))
DDK_HDR := $(OBJ)/ddk/ndis.h

# Both x86 packages use the NDIS 5.1 headers and link for NT 5.0.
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

ifeq ($(TARGET_OS),win2k)
PKG_FILES += $(PKG)/win2k-scan.exe
$(PKG)/win2k-scan.exe: $(BUILD)/xp-scan.exe | $(PKG)
	cp "$<" "$@"
endif

.PHONY: package archive FORCE
archive: $(ZIP)
$(ZIP): $(PKG_FILES) tools/archive-package.py Makefile $(OBJ)/epoch | package
	$(PYTHON) tools/archive-package.py "$@" $(PKG_FILES)

package: $(PKG_FILES) $(MAP)
	cd "$(FIRMWARE)" && sha256sum --check SHA256SUMS
	cmp "$(FIRMWARE)/brcmfmac43143.bin" "$(PKG)/brcmfmac43143.bin"
	$(WINDOWS_NOTICES) | cmp - "$(PKG)/LICENSES.txt"
	$(RM) "$(PKG)/brcmfmac-win-LICENSE.txt" "$(PKG)/BCM43143-NOTICE.txt" "$(PKG)/LICENCE.broadcom_bcm43xx"
ifeq ($(ARCH),amd64)
	$(RM) "$(PKG)/brcmfmac.sys"
endif
	$(PYTHON) tools/check-driver.py "$(PKG)/$(DRIVER)" "$(ARCH)" "$(TARGET_OS)"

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

$(PKG)/$(DRIVER): $(SYMBOLS) | $(PKG)
	$(CROSS)objcopy --strip-all "$<" "$@"

# A UTF-8 BOM lets Windows 2000 Notepad recognize the Broadcom agreement.
WINDOWS_NOTICES = LC_ALL=C awk 'BEGIN { printf "\357\273\277"; ORS = "\r\n" } \
	FNR == 1 && NR > 1 { print "" } { sub(/\r$$/, ""); print }' $(NOTICE_SOURCES)

$(PKG)/LICENSES.txt: $(NOTICE_SOURCES) Makefile | $(PKG)
	$(WINDOWS_NOTICES) > "$@"

$(PKG)/brcmfmac43143.bin: $(FIRMWARE)/brcmfmac43143.bin | $(PKG)
	cp "$<" "$@"

.PHONY: xp-scan
xp-scan: $(BUILD)/xp-scan.exe

$(BUILD)/xp-scan.exe: tests/xp-scan.c Makefile $(OBJ)/epoch
	$(KCC) -std=gnu11 -Wall -Wextra -Os -s -D_WIN32_WINNT=$(SCAN_WINVER) -DWINVER=$(SCAN_WINVER) \
		-Wl,--subsystem,console:5.$(SCAN_MINOR),--major-os-version,5,--minor-os-version,$(SCAN_MINOR),--insert-timestamp \
		"$<" -lsetupapi -ladvapi32 -o "$@"

ifeq ($(ARCH),amd64)
WINE ?= wine64
.PHONY: test-wifi
test-wifi: $(OBJ)/wifi-replay.exe
	WINEDEBUG=-all $(WINE) "$<"

$(OBJ)/wifi-replay.exe: tests/wifi-replay.c wdi/scan.c wdi/scan.h wdi/adapter.h src/wifi.c src/wifi.h src/usb.h src/fwproto.h $(DDK_HDR) Makefile
	$(KCC) $(KCPPFLAGS) -std=gnu11 -O2 -Wall -Wextra -D_AMD64_=1 \
		-mnop-fun-dllimport -iquote src "$<" -o "$@"
endif

-include $(OBJECTS:.o=.d)
endif

INF_FLAGS_i386 := -DBRCM_X86
INF_FLAGS_amd64 := -DBRCM_AMD64
INF_FLAGS_all := $(INF_FLAGS_i386) $(INF_FLAGS_amd64)
$(PKG)/brcmfmac.inf: packaging/brcmfmac.inf.in Makefile | $(PKG)
	$(or $(KCC),i686-w64-mingw32-gcc) -E -x c -P -traditional-cpp -undef -nostdinc $(INF_FLAGS_$(ARCH)) "$<" -o "$@.tmp"
	sed 's/$$/\r/' "$@.tmp" > "$@"
	$(RM) "$@.tmp"
