#---------------------------------------------------------------------------------
# Honkai-Impact-3rd-nx -- Native deko3d Nintendo Switch Port
# Author: Bánh Mì | Version: 1.0
# Output: sdmc:/switch/Honkai-Impact-3rd-nx/Honkai-Impact-3rd-nx.nro
#---------------------------------------------------------------------------------
.SUFFIXES:
ifeq ($(strip $(DEVKITPRO)),)
$(error "Set DEVKITPRO in your environment. (export DEVKITPRO=/opt/devkitpro)")
endif
include $(DEVKITPRO)/libnx/switch_rules

TARGET      := Honkai-Impact-3rd-nx
APP_TITLE   := Honkai Impact 3rd
APP_AUTHOR  := Banh Mi
APP_VERSION := 1.0
APP_ICON    := ../../resources/icon_256.jpg
export APP_TITLE APP_AUTHOR APP_VERSION APP_ICON

BUILD    := .tmp/build-deko3d
SOURCES  := source source/dkgles3
INCLUDES := source source/dkgles3

ARCH := -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE

CFLAGS   := -g -Wall -O3 -fno-omit-frame-pointer -ffunction-sections -fdata-sections $(ARCH) \
            -DBH3_BACKEND_DEKO3D=1 -DHF_BACKEND_DEKO3D=1 -DCRASH_BT_DEPTH=24 \
            $(INCLUDE) -D__SWITCH__
CXXFLAGS := $(CFLAGS) -fno-rtti -fno-exceptions -std=gnu++17
ASFLAGS  := -g $(ARCH)

LDFLAGS   = -specs=$(DEVKITPRO)/libnx/switch.specs -g $(ARCH) -Wl,--gc-sections -Wl,-Map,$(notdir $*.map) \
            -Wl,--wrap=diagAbortWithResult -Wl,--wrap=svcBreak -Wl,--wrap=abort -Wl,--wrap=__assert_func -Wl,--wrap=_exit

# 100% Native deko3d -- ZERO Mesa, ZERO Gallium, ZERO Nouveau, ZERO Vulkan!
LIBS := -ldeko3d -lpng -lz -lnx -lm -lstdc++
LIBDIRS := $(PORTLIBS) $(LIBNX)

# Profile-Guided Optimization (PGO=none | gen | use)
PGO ?= none
ifeq ($(PGO),gen)
CFLAGS  += -fprofile-generate=/switch/Honkai-Impact-3rd-nx/pgo -fprofile-update=atomic -DBH3_PGO_GEN=1
LDFLAGS += -fprofile-generate=/switch/Honkai-Impact-3rd-nx/pgo
LIBS    += -lgcov
else ifeq ($(PGO),use)
CFLAGS  += -fprofile-use=../../.tmp/pgo -fprofile-correction -Wno-error=coverage-mismatch -fbranch-probabilities -fvpt -funroll-loops -fpeel-loops -ftracer -DBH3_PGO_USE=1
LDFLAGS += -fprofile-use=../../.tmp/pgo
endif

ifneq ($(IN_BUILD),1)
export IN_BUILD := 1
export OUTPUT   := ../$(TARGET)
export VPATH    := $(foreach dir,$(SOURCES),../../$(dir))
export DEPSDIR  := .

CFILES   := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.c)))
CPPFILES := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.cpp)))
SFILES   := $(foreach dir,$(SOURCES),$(notdir $(wildcard $(dir)/*.s)))

export LD := $(CXX)
export OFILES   := $(SFILES:.s=.o) $(CPPFILES:.cpp=.o) $(CFILES:.c=.o)
export INCLUDE  := $(foreach dir,$(INCLUDES),-I../../$(dir)) \
                   -I$(PORTLIBS)/include -I$(LIBNX)/include -I.
export LIBPATHS := -L$(PORTLIBS)/lib -L$(LIBNX)/lib

.PHONY: all clean
all: $(BUILD)
	@$(MAKE) --no-print-directory -C $(BUILD) -f ../../Makefile
	@mkdir -p switch/Honkai-Impact-3rd-nx/logs/shaders switch/Honkai-Impact-3rd-nx/logs/dumped_shaders
	@cp -f .tmp/$(TARGET).nro switch/Honkai-Impact-3rd-nx/$(TARGET).nro
	@echo "staged ... switch/Honkai-Impact-3rd-nx/$(TARGET).nro"
$(BUILD):
	@mkdir -p $@
clean:
	@rm -fr $(BUILD) .tmp/$(TARGET).nro .tmp/$(TARGET).nacp .tmp/$(TARGET).elf switch/Honkai-Impact-3rd-nx/$(TARGET).nro
else
DEPENDS := $(OFILES:.o=.d)
NROFLAGS := --icon=$(APP_ICON) --nacp=$(OUTPUT).nacp
all : $(OUTPUT).nro
$(OUTPUT).nacp: ../../Makefile
	@nacptool --create "$(APP_TITLE)" "$(APP_AUTHOR)" "$(APP_VERSION)" $@ $(NACPFLAGS)
	@echo built ... $(notdir $@)
$(OUTPUT).nro : $(OUTPUT).elf $(OUTPUT).nacp
$(OUTPUT).elf : $(OFILES)
-include $(DEPENDS)
endif
