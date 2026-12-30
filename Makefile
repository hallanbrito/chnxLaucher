# chnxLaucher - build com devkitPro (devkitA64 + libnx + portlibs)
# Uso:  make            -> chnxLaucher.nro
#       make clean
# Requer DEVKITPRO apontando para a instalacao (ex.: /opt/devkitpro).
# Na imagem Docker oficial devkitpro/devkita64 isso ja vem pronto.

ifeq ($(strip $(DEVKITPRO)),)
$(error Defina DEVKITPRO (ex.: export DEVKITPRO=/opt/devkitpro))
endif

TARGET      := chnxLaucher
BUILD       := build
SOURCES     := source
ROMFS       := romfs
APP_TITLE   := chnxLaucher
APP_AUTHOR  := Hallan
APP_VERSION := 0.3.2
# Se icon.jpg nao estiver no repo, usa o icone padrao do libnx.
ICON        := $(if $(wildcard icon.jpg),icon.jpg,$(DEVKITPRO)/libnx/default_icon.jpg)

DEVKITA64   := $(DEVKITPRO)/devkitA64
PORTLIBS    := $(DEVKITPRO)/portlibs/switch
LIBNX       := $(DEVKITPRO)/libnx
TOOLS       := $(DEVKITPRO)/tools/bin

CXX         := $(DEVKITA64)/bin/aarch64-none-elf-g++
ARCH        := -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE
CXXFLAGS    := -g -O2 -Wall -Wextra -ffunction-sections -fdata-sections \
               $(ARCH) -D__SWITCH__ -std=gnu++17 -fno-rtti -fno-exceptions \
               -I$(LIBNX)/include -I$(PORTLIBS)/include -I$(SOURCES)
LDFLAGS     := -specs=$(LIBNX)/switch.specs -g $(ARCH) \
               -Wl,-Map,$(BUILD)/$(TARGET).map -Wl,--gc-sections \
               -L$(PORTLIBS)/lib -L$(LIBNX)/lib
LIBS        := -lSDL2_ttf -lSDL2_image -lSDL2 -lfreetype -lharfbuzz -lpng16 -ljpeg -lwebp -lbz2 \
               -lcurl -lmbedtls -lmbedx509 -lmbedcrypto -lz \
               -lEGL -lglapi -ldrm_nouveau -lnx -lm -lpthread

CPPFILES    := $(wildcard $(SOURCES)/*.cpp)
OBJECTS     := $(patsubst $(SOURCES)/%.cpp,$(BUILD)/%.o,$(CPPFILES))
DEPS        := $(OBJECTS:.o=.d)

.PHONY: all clean
all: $(TARGET).nro

$(BUILD):
	@mkdir -p $@

$(BUILD)/%.o: $(SOURCES)/%.cpp | $(BUILD)
	$(CXX) $(CXXFLAGS) -MMD -MP -c $< -o $@

$(BUILD)/$(TARGET).elf: $(OBJECTS)
	$(CXX) $(LDFLAGS) $(OBJECTS) $(LIBS) -o $@

$(BUILD)/$(TARGET).nacp: | $(BUILD)
	$(TOOLS)/nacptool --create "$(APP_TITLE)" "$(APP_AUTHOR)" "$(APP_VERSION)" $@

$(TARGET).nro: $(BUILD)/$(TARGET).elf $(BUILD)/$(TARGET).nacp
	$(TOOLS)/elf2nro $< $@ --icon=$(ICON) --nacp=$(BUILD)/$(TARGET).nacp --romfsdir=$(ROMFS)
	@echo "Gerado: $@"

clean:
	rm -rf $(BUILD) $(TARGET).nro

-include $(DEPS)
