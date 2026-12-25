.SUFFIXES:

ifeq ($(strip $(DEVKITARM)),)
$(error DEVKITARM n'est pas defini)
endif

TOPDIR ?= $(CURDIR)
PROJECT_ROOT := $(abspath $(TOPDIR))
TARGET := FlashGamesHub
BUILD := build
SOURCES := source
INCLUDES := include
ROMFS := romfs
ARCH := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
LIBDIRS := $(DEVKITPRO)/libctru $(DEVKITPRO)/portlibs/3ds
INCLUDE := $(foreach dir,$(INCLUDES),-I$(PROJECT_ROOT)/$(dir)) $(foreach dir,$(LIBDIRS),-I$(dir)/include) -I$(PROJECT_ROOT)/$(BUILD)

# Use the shell's PATH for the recursive make instead of passing a Windows
# executable path into MSYS/bash or WSL.
MAKE := make

APP_TITLE := Flash Games Hub
APP_DESCRIPTION := Nintendo 3DS homebrew game catalog / catalogue homebrew
APP_AUTHOR := Flash Games Hub
APP_ICON := $(PROJECT_ROOT)/assets/hub-icon.png
APP_BANNER := $(PROJECT_ROOT)/assets/hub-banner.png
APP_BANNER_AUDIO := $(PROJECT_ROOT)/assets/silence.wav
RSF := $(PROJECT_ROOT)/cia.rsf
TOOLS := $(DEVKITPRO)/tools/bin
HUB_VERSION ?= 0.5.3

CFLAGS := -g -Wall -Wextra -O2 -mword-relocations -ffunction-sections $(ARCH) -D__3DS__ -DHUB_VERSION=\"$(HUB_VERSION)\" $(INCLUDE)
CXXFLAGS := $(CFLAGS) -fno-rtti -fno-exceptions -std=gnu++17
ASFLAGS := -g $(ARCH)
LDFLAGS := -specs=3dsx.specs -g $(ARCH) -Wl,--gc-sections
CPPFLAGS := -DCURL_STATICLIB
LIBS := -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -lz -lcitro2d -lcitro3d -lctru -lm
include $(DEVKITARM)/3ds_rules

ifneq ($(BUILD),$(notdir $(CURDIR)))

export DEVKITPRO DEVKITARM
export OUTPUT := $(CURDIR)/$(TARGET)
export TOPDIR := $(CURDIR)
export VPATH := $(foreach dir,$(SOURCES),$(CURDIR)/$(dir))
export DEPSDIR := $(CURDIR)/$(BUILD)

CPPFILES := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))
ASMFILES := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.S)))
export OFILES_SOURCES := $(CPPFILES:.cpp=.o) $(ASMFILES:.S=.o)
export OFILES := $(OFILES_SOURCES)
export LD := $(CXX)
export LIBPATHS := $(foreach dir,$(LIBDIRS),-L$(dir)/lib)
export INCLUDE
export _3DSXDEPS := $(OUTPUT).smdh $(addprefix $(PROJECT_ROOT)/$(ROMFS)/,catalog.json hub.json catalog.json.sig hub.json.sig catalog-signing-public.pem ca-bundle.pem) $(wildcard $(PROJECT_ROOT)/$(ROMFS)/data/covers/*.t3x)
export _3DSXFLAGS += --smdh=$(OUTPUT).smdh --romfs=$(CURDIR)/$(ROMFS)

.PHONY: all clean prepare-romfs
all: prepare-romfs $(BUILD)
	@$(MAKE) --no-print-directory DEVKITPRO="$(DEVKITPRO)" DEVKITARM="$(DEVKITARM)" -C $(BUILD) -f ../Makefile
	@$(TOOLS)/bannertool.exe makesmdh -s "$(APP_TITLE)" -l "$(APP_DESCRIPTION)" -p "$(APP_AUTHOR)" -i "$(APP_ICON)" -f visible,nosavebackups -o "$(BUILD)/hub.icn"
	@$(TOOLS)/bannertool.exe makebanner -i "$(APP_BANNER)" -a "$(APP_BANNER_AUDIO)" -o "$(BUILD)/hub.bnr"
	@$(TOOLS)/makerom.exe -f cia -o "$(OUTPUT).cia" -target t -elf "$(OUTPUT).elf" -icon "$(BUILD)/hub.icn" -banner "$(BUILD)/hub.bnr" -rsf "$(RSF)"
	@echo built ... $(TARGET).cia

prepare-romfs:
	@mkdir -p "$(PROJECT_ROOT)/romfs"
	@cmp -s "$(PROJECT_ROOT)/data/catalog.json" "$(PROJECT_ROOT)/romfs/catalog.json" || cp "$(PROJECT_ROOT)/data/catalog.json" "$(PROJECT_ROOT)/romfs/catalog.json"
	@cmp -s "$(PROJECT_ROOT)/data/hub.json" "$(PROJECT_ROOT)/romfs/hub.json" || cp "$(PROJECT_ROOT)/data/hub.json" "$(PROJECT_ROOT)/romfs/hub.json"
	@cmp -s "$(PROJECT_ROOT)/data/catalog.json.sig" "$(PROJECT_ROOT)/romfs/catalog.json.sig" || cp "$(PROJECT_ROOT)/data/catalog.json.sig" "$(PROJECT_ROOT)/romfs/catalog.json.sig"
	@cmp -s "$(PROJECT_ROOT)/data/hub.json.sig" "$(PROJECT_ROOT)/romfs/hub.json.sig" || cp "$(PROJECT_ROOT)/data/hub.json.sig" "$(PROJECT_ROOT)/romfs/hub.json.sig"
	@cmp -s "$(PROJECT_ROOT)/keys/manifest-signing-public.pem" "$(PROJECT_ROOT)/romfs/catalog-signing-public.pem" || cp "$(PROJECT_ROOT)/keys/manifest-signing-public.pem" "$(PROJECT_ROOT)/romfs/catalog-signing-public.pem"
	@mkdir -p "$(PROJECT_ROOT)/romfs/data/covers"
	@for file in "$(PROJECT_ROOT)"/data/covers/*.t3x; do [ -f "$$file" ] || continue; name=$$(basename "$$file"); cmp -s "$$file" "$(PROJECT_ROOT)/romfs/data/covers/$$name" || cp "$$file" "$(PROJECT_ROOT)/romfs/data/covers/$$name"; done

$(BUILD):
	@mkdir -p $@

clean:
	@echo clean ...
	@rm -fr $(BUILD) $(OUTPUT).3dsx $(OUTPUT).cia $(OUTPUT).smdh $(OUTPUT).elf

else

.PHONY: all
all: $(OUTPUT).3dsx

$(OUTPUT).3dsx: $(OUTPUT).elf $(_3DSXDEPS)
$(OUTPUT).elf: $(OFILES)
$(OFILES_SOURCES):
embedded_romfs.o: $(addprefix $(PROJECT_ROOT)/$(ROMFS)/,catalog.json hub.json catalog.json.sig hub.json.sig catalog-signing-public.pem ca-bundle.pem)

-include $(DEPSDIR)/*.d

endif
