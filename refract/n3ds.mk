# Cross-build the 3DS homebrew runtime from the host checkout.
CROSS := $(DEVKITARM)/bin/arm-none-eabi-
CTRU := $(DEVKITPRO)/libctru
ARCH := -march=armv6k -mtune=mpcore -mfloat-abi=hard -mtp=soft
AT3 := refract/third_party/at3_standalone
CPPFLAGS := -D__3DS__ -Iinclude -Irefract/include -Irefract/src -Irefract/startup -I$(AT3) -I"$(CTRU)/include"
CXXFLAGS := $(ARCH) -std=gnu++20 -O2 -ffunction-sections -fdata-sections
ifneq ($(strip $(PSPRISM_3DS_INPUT_SCRIPT)),)
$(OBJDIR)/refract/src/host/n3ds/frontend.o: CPPFLAGS += -DPSPRISM_3DS_INPUT_SCRIPT='"$(PSPRISM_3DS_INPUT_SCRIPT)"'
endif

SOURCES := refract/startup/n3ds.cpp refract/startup/arm11.cpp refract/startup/services.cpp \
    refract/src/runtime.cpp refract/src/utility_data.cpp refract/src/host/common.cpp \
    refract/src/host/n3ds/artwork.cpp refract/src/host/n3ds/lower_screen.cpp \
    refract/src/host/n3ds/touch_dialog.cpp \
    refract/src/host/n3ds/frontend.cpp refract/src/host/n3ds/geometry.cpp \
    refract/src/host/n3ds/audio.cpp refract/src/host/n3ds/thread.cpp refract/src/host/audio_engine.cpp \
    refract/src/stubs/mpeg/media_engine.cpp \
    $(addprefix $(AT3)/,compat.cpp atrac3plusdsp.cpp atrac.cpp atrac3plus.cpp \
        fft.cpp atrac3.cpp mem.cpp atrac3plusdec.cpp get_bits.cpp)
ifneq ($(strip $(PSPRISM_3DS_FFMPEG)),)
CPPFLAGS += -DREFRACT_HAS_FFMPEG=1 -I"$(PSPRISM_3DS_FFMPEG)/include"
MEDIA_LIBS := -L"$(PSPRISM_3DS_FFMPEG)/lib" -lavcodec -lswscale -lavutil
endif

GUEST_SOURCES := $(wildcard $(SUPPORT)/steps_*.cpp)
GUEST_OBJECTS := $(patsubst $(SUPPORT)/%.cpp,$(OBJDIR)/guest/%.o,$(GUEST_SOURCES))

OBJECTS := $(addprefix $(OBJDIR)/,$(SOURCES:.cpp=.o)) $(OBJDIR)/equal.o $(OBJDIR)/logo.o

# Optimize the rendering, audio mixing and ATRAC loops without enabling
# fast math or increasing the size of the generated instruction helpers.
$(OBJDIR)/refract/src/runtime.o $(OBJDIR)/refract/src/host/n3ds/geometry.o \
$(OBJDIR)/refract/src/host/audio_engine.o $(OBJDIR)/$(AT3)/%.o: CXXFLAGS += -O3 -fno-math-errno

$(OUT): $(OBJECTS) $(GUEST_OBJECTS) $(GUEST) $(NAME_ASM) $(OBJDIR)/shader.o
	"$(CROSS)g++" $(ARCH) -specs=3dsx.specs -Wl,--wrap=pthread_create $^ -L"$(CTRU)/lib" $(MEDIA_LIBS) -lcitro3d -lctru -lm -o "$@"

$(OBJDIR)/%.o: %.cpp
	@mkdir -p "$(dir $@)"
	"$(CROSS)g++" $(CPPFLAGS) $(CXXFLAGS) -MMD -MP -c "$<" -o "$@"

$(OBJDIR)/guest/%.o: $(SUPPORT)/%.cpp
	@mkdir -p "$(dir $@)"
	"$(CROSS)g++" $(CPPFLAGS) $(CXXFLAGS) -Os -MMD -MP -c "$<" -o "$@"

.PHONY: verify-guest
verify-guest: $(GUEST_OBJECTS)

-include $(OBJECTS:.o=.d) $(GUEST_OBJECTS:.o=.d)

$(OBJDIR)/geometry.shbin: refract/src/host/n3ds/geometry.v.pica
	@mkdir -p "$(dir $@)"
	"$(DEVKITPRO)/tools/bin/picasso" -o "$@" "$<"

$(OBJDIR)/logo.o: refract/src/host/n3ds/logo.S data/psprism_logo.png
	@mkdir -p "$(dir $@)"
	"$(CROSS)gcc" $(ARCH) -c "$<" -o "$@"

$(OBJDIR)/equal.o: refract/src/host/n3ds/equal.S
	@mkdir -p "$(dir $@)"
	"$(CROSS)gcc" $(ARCH) -c "$<" -o "$@"

$(OBJDIR)/shader.o: $(OBJDIR)/geometry.shbin refract/src/host/n3ds/shader.S
	"$(CROSS)gcc" $(ARCH) -DPSPRISM_SHADER='"$<"' -c refract/src/host/n3ds/shader.S -o "$@"
