DEVKITPRO   := C:/devkitPro
DEVKITARM   := $(DEVKITPRO)/devkitARM
LIBCTRU     := $(DEVKITPRO)/libctru
TOOLS_BIN   := $(DEVKITPRO)/tools/bin

CC          := $(DEVKITARM)/bin/arm-none-eabi-gcc.exe
CXX         := $(DEVKITARM)/bin/arm-none-eabi-g++.exe
AS          := $(DEVKITARM)/bin/arm-none-eabi-gcc.exe
3DSXTOOL    := $(TOOLS_BIN)/3dsxtool.exe
PICASSO     := $(TOOLS_BIN)/picasso.exe
BIN2S       := $(TOOLS_BIN)/bin2s.exe

ROOT        := ../..
BUILD_DIR   := $(ROOT)/build-3ds
OBJ_DIR     := $(BUILD_DIR)/obj

ARCH        := -march=armv6k -mtune=mpcore -mfpu=vfp -mfloat-abi=hard
COMMON_DEF  := -D__3DS__ -DNEW3DS
INCLUDES    := -Iinclude -I$(ROOT)/runtime -I$(ROOT)/src/recomp -I$(ROOT)/src/recomp/overlays -I$(LIBCTRU)/include

CFLAGS_BASE := $(ARCH) $(COMMON_DEF) -g -O2 -ffunction-sections -fdata-sections -MMD -MP $(INCLUDES)
CFLAGS_GAME := $(CFLAGS_BASE) -std=gnu11 -Wno-unused-variable -Wno-unused-but-set-variable -Wno-unused-label -fno-strict-aliasing
CFLAGS_PAL  := $(filter-out -O2,$(CFLAGS_BASE)) -O3 -std=gnu11 -Wall -Wextra

LDFLAGS     := $(ARCH) -specs=3dsx.specs -Wl,--wrap=main -Wl,--gc-sections
LIBS        := -L$(LIBCTRU)/lib -lcitro3d -lctru -lm

RUNTIME_SRCS := $(wildcard $(ROOT)/runtime/*.c)
RECOMP_SRCS  := $(wildcard $(ROOT)/src/recomp/*.c)
OVL_SRCS     := $(wildcard $(ROOT)/src/recomp/overlays/*.c)
PAL_SRCS     := $(wildcard src/*.c)

RUNTIME_OBJS := $(patsubst $(ROOT)/runtime/%.c,$(OBJ_DIR)/runtime/%.o,$(RUNTIME_SRCS))
RECOMP_OBJS  := $(patsubst $(ROOT)/src/recomp/%.c,$(OBJ_DIR)/recomp/%.o,$(RECOMP_SRCS))
OVL_OBJS     := $(patsubst $(ROOT)/src/recomp/overlays/%.c,$(OBJ_DIR)/overlays/%.o,$(OVL_SRCS))
PAL_OBJS     := $(patsubst src/%.c,$(OBJ_DIR)/pal/%.o,$(PAL_SRCS))
SHADER_OBJ   := $(OBJ_DIR)/gen/vshader_shbin.o
EXE_OBJ      := $(OBJ_DIR)/gen/slpm_exe.o

ALL_OBJS     := $(RUNTIME_OBJS) $(RECOMP_OBJS) $(OVL_OBJS) $(PAL_OBJS) $(SHADER_OBJ) $(EXE_OBJ)
DEPS         := $(RUNTIME_OBJS:.o=.d) $(RECOMP_OBJS:.o=.d) $(OVL_OBJS:.o=.d) $(PAL_OBJS:.o=.d)

TARGET_ELF   := $(BUILD_DIR)/mgs1.elf
TARGET_3DSX  := $(BUILD_DIR)/mgs1.3dsx

.PHONY: all clean pal_objs

all: $(TARGET_3DSX)

pal_objs: $(PAL_OBJS) $(SHADER_OBJ)

$(TARGET_3DSX): $(TARGET_ELF)
	$(3DSXTOOL) $< $@

$(TARGET_ELF): $(ALL_OBJS)
	$(CC) $(ALL_OBJS) $(LDFLAGS) $(LIBS) -o $@

$(OBJ_DIR)/runtime/%.o: $(ROOT)/runtime/%.c
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -O2,$(CFLAGS_GAME)) -O3 -c $< -o $@

$(OBJ_DIR)/recomp/%.o: $(ROOT)/src/recomp/%.c
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -O2,$(CFLAGS_GAME)) -O3 -DPS1_INLINE_MEM -c $< -o $@

$(OBJ_DIR)/overlays/%.o: $(ROOT)/src/recomp/overlays/%.c
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -O2,$(CFLAGS_GAME)) -O3 -c $< -o $@

$(OBJ_DIR)/pal/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_PAL) -c $< -o $@

$(SHADER_OBJ): shaders/vshader.v.pica
	@mkdir -p $(dir $@)
	$(PICASSO) -o $(BUILD_DIR)/vshader.shbin $<
	$(BIN2S) $(BUILD_DIR)/vshader.shbin > $(BUILD_DIR)/vshader_shbin.s
	$(AS) $(ARCH) -c $(BUILD_DIR)/vshader_shbin.s -o $@

$(EXE_OBJ): $(ROOT)/assets/disc1/SLPM_862.47
	@mkdir -p $(dir $@)
	$(BIN2S) $< > $(BUILD_DIR)/slpm_exe.s
	$(AS) $(ARCH) -c $(BUILD_DIR)/slpm_exe.s -o $@

clean:
	rm -rf $(BUILD_DIR)

-include $(DEPS)
