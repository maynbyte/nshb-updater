#---------------------------------------------------------------------------------
# NSHB Updater — Nintendo Switch (devkitA64 + libnx) & Desktop Makefile
#---------------------------------------------------------------------------------
.SUFFIXES:

ifeq ($(strip $(DEVKITPRO)),)
# Allow running desktop test targets without DEVKITPRO installed
.PHONY: desktop-test clean-desktop
desktop-test:
	cmake -S . -B build-desktop -DCMAKE_BUILD_TYPE=Debug
	cmake --build build-desktop -j$$(nproc)
	ctest --test-dir build-desktop --output-on-failure

clean-desktop:
	rm -rf build-desktop

all:
	@echo "DEVKITPRO is not set. Run 'make desktop-test' for desktop tests, or set DEVKITPRO for Switch NRO builds (see docs/SETUP_WSL.md)."
	@exit 1
else

TOPDIR ?= $(CURDIR)
include $(DEVKITPRO)/libnx/switch_rules

#---------------------------------------------------------------------------------
# Application metadata (embedded into NRO NACP)
#---------------------------------------------------------------------------------
APP_TITLE   := NSHB Updater
APP_AUTHOR  := maynbyte
APP_VERSION := 0.1.0

TARGET      := NSHB-Updater
BUILD       := build
SOURCES     := source source/core source/platform source/ui
DATA        :=
INCLUDES    := source
ROMFS       := romfs

#---------------------------------------------------------------------------------
# Optional portlibs auto-detection (switch-sdl2, switch-sdl2_ttf, switch-sdl2_image, switch-curl)
#---------------------------------------------------------------------------------
PKG_CONFIG     := $(DEVKITPRO)/portlibs/switch/bin/aarch64-none-elf-pkg-config
HAS_SDL2       := $(shell $(PKG_CONFIG) --exists sdl2 2>/dev/null && echo 1)
HAS_SDL2_TTF   := $(shell $(PKG_CONFIG) --exists SDL2_ttf 2>/dev/null && echo 1)
HAS_SDL2_IMAGE := $(shell $(PKG_CONFIG) --exists SDL2_image 2>/dev/null && echo 1)
HAS_CURL       := $(shell $(PKG_CONFIG) --exists libcurl 2>/dev/null && echo 1)

EXTRA_DEFINES :=
EXTRA_CFLAGS  :=
EXTRA_LIBS    :=

ifeq ($(HAS_SDL2),1)
EXTRA_DEFINES += -DNSHB_USE_SDL2
ifeq ($(HAS_SDL2_TTF),1)
EXTRA_DEFINES += -DNSHB_USE_SDL2_TTF
EXTRA_CFLAGS  += $(shell $(PKG_CONFIG) --cflags SDL2_ttf)
EXTRA_LIBS    += $(shell $(PKG_CONFIG) --libs --static SDL2_ttf)
endif
ifeq ($(HAS_SDL2_IMAGE),1)
EXTRA_DEFINES += -DNSHB_USE_SDL2_IMAGE
EXTRA_CFLAGS  += $(shell $(PKG_CONFIG) --cflags SDL2_image)
EXTRA_LIBS    += $(shell $(PKG_CONFIG) --libs --static SDL2_image)
endif
EXTRA_CFLAGS  += $(shell $(PKG_CONFIG) --cflags sdl2)
EXTRA_LIBS    += $(shell $(PKG_CONFIG) --libs --static sdl2)
endif

ifeq ($(HAS_CURL),1)
EXTRA_DEFINES += -DNSHB_HAS_CURL
EXTRA_CFLAGS  += $(shell $(PKG_CONFIG) --cflags libcurl)
EXTRA_LIBS    += $(shell $(PKG_CONFIG) --libs --static libcurl)
endif

#---------------------------------------------------------------------------------
# Compiler and linker options
#---------------------------------------------------------------------------------
ARCH     := -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE

CFLAGS   := -g -Wall -Wextra -O2 -ffunction-sections $(ARCH) $(DEFINES) $(EXTRA_DEFINES) $(EXTRA_CFLAGS)
CFLAGS   += $(INCLUDE) -D__SWITCH__

CXXFLAGS := $(CFLAGS) -fno-rtti -fno-exceptions -std=gnu++17
ASFLAGS  := -g $(ARCH)
LDFLAGS  := -specs=$(DEVKITPRO)/libnx/switch.specs -g $(ARCH) -Wl,-Map,$(notdir $*.map)

LIBS     := $(EXTRA_LIBS) -lnx
LIBDIRS  := $(PORTLIBS) $(LIBNX)

#---------------------------------------------------------------------------------
# Build rules (standard devkitPro libnx pattern)
#---------------------------------------------------------------------------------
ifneq ($(BUILD),$(notdir $(CURDIR)))

export OUTPUT  := $(CURDIR)/$(TARGET)
export TOPDIR  := $(CURDIR)
export VPATH   := $(foreach dir,$(SOURCES),$(CURDIR)/$(dir))
export DEPSDIR := $(CURDIR)/$(BUILD)

CFILES   := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CPPFILES := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))
SFILES   := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))

export LD      := $(CXX)
export OFILES_SOURCES := $(CPPFILES:.cpp=.o) $(CFILES:.c=.o) $(SFILES:.s=.o)
export OFILES  := $(OFILES_SOURCES)
export HFILES  :=
export INCLUDE := $(foreach dir,$(INCLUDES),-I$(CURDIR)/$(dir)) \
                  $(foreach dir,$(LIBDIRS),-I$(dir)/include) \
                  -I$(CURDIR)/$(BUILD)

export LIBPATHS := $(foreach dir,$(LIBDIRS),-L$(dir)/lib)

export BUILD_EXEFS_SRC := $(TOPDIR)/$(EXEFS_SRC)

ifeq ($(strip $(ICON)),)
	icons := $(wildcard *.jpg)
	ifneq (,$(findstring $(TARGET).jpg,$(icons)))
		export APP_ICON := $(TOPDIR)/$(TARGET).jpg
	else
		ifneq (,$(findstring icon.jpg,$(icons)))
			export APP_ICON := $(TOPDIR)/icon.jpg
		endif
	endif
else
	export APP_ICON := $(TOPDIR)/$(ICON)
endif

ifeq ($(strip $(NO_ICON)),)
	export NROFLAGS += --icon=$(APP_ICON)
endif

ifeq ($(strip $(NO_NACP)),)
	export NROFLAGS += --nacp=$(CURDIR)/$(TARGET).nacp
endif

ifneq ($(APP_TITLEID),)
	export NACPFLAGS += --titleid=$(APP_TITLEID)
endif

ifneq ($(ROMFS),)
	export NROFLAGS += --romfsdir=$(CURDIR)/$(ROMFS)
endif

.PHONY: $(BUILD) clean all desktop-test clean-desktop

all: $(BUILD)

$(BUILD):
	@[ -d $@ ] || mkdir -p $@
	@$(MAKE) --no-print-directory -C $(BUILD) -f $(CURDIR)/Makefile

clean:
	@echo clean ...
	@rm -fr $(BUILD) $(TARGET).nro $(TARGET).nacp $(TARGET).elf

desktop-test:
	cmake -S . -B build-desktop -DCMAKE_BUILD_TYPE=Debug
	cmake --build build-desktop -j$$(nproc)
	ctest --test-dir build-desktop --output-on-failure

clean-desktop:
	rm -rf build-desktop

else

.PHONY: all

DEPENDS := $(OFILES:.o=.d)

all: $(OUTPUT).nro

$(OUTPUT).nro: $(OUTPUT).elf $(OUTPUT).nacp
$(OUTPUT).elf: $(OFILES)

-include $(DEPENDS)

endif

endif
