ifeq ($(OS),Windows_NT)
  DEVKITPRO ?= C:/devkitPro
  EXE       := .exe
else
  DEVKITPRO ?= /opt/devkitpro
  EXE       :=
endif

DEVKITARM   := $(DEVKITPRO)/devkitARM
LIBCTRU     := $(DEVKITPRO)/libctru
TOOLS_BIN   := $(DEVKITPRO)/tools/bin

CC          := $(DEVKITARM)/bin/arm-none-eabi-gcc$(EXE)
CXX         := $(DEVKITARM)/bin/arm-none-eabi-g++$(EXE)
AS          := $(DEVKITARM)/bin/arm-none-eabi-gcc$(EXE)
3DSXTOOL    := $(TOOLS_BIN)/3dsxtool$(EXE)
PICASSO     := $(TOOLS_BIN)/picasso$(EXE)
BIN2S       := $(TOOLS_BIN)/bin2s$(EXE)

ROOT        := ../..
BUILD_DIR   := $(ROOT)/build-3ds
OBJ_DIR     := $(BUILD_DIR)/obj
RECOMP_DIR  := $(ROOT)/src/recomp
VR_DIR      := $(ROOT)/src/recomp_disc3
EXE_SRC     := $(ROOT)/assets/disc1/SLPM_862.47
VR_EXE_SRC  := $(ROOT)/assets/disc3/SLPM_862.49
TARGET_NAME := mgs1

WITH_DISC3  ?= auto
ifeq ($(WITH_DISC3),0)
  HAS_VR    := 0
else
  HAS_VR    := $(if $(and $(wildcard $(VR_DIR)/vr_recomp_funcs.h),$(wildcard $(VR_EXE_SRC))),1,0)
endif

ARCH        := -march=armv6k -mtune=mpcore -mfpu=vfp -mfloat-abi=hard
COMMON_DEF  := -D__3DS__ -DNEW3DS
INCLUDES    := -Iinclude -I$(ROOT)/runtime -I$(RECOMP_DIR) -I$(RECOMP_DIR)/overlays -I$(LIBCTRU)/include
ifeq ($(HAS_VR),1)
INCLUDES    += -I$(VR_DIR) -I$(VR_DIR)/overlays
endif

CFLAGS_BASE := $(ARCH) $(COMMON_DEF) -g -O2 -ffunction-sections -fdata-sections -MMD -MP $(INCLUDES)
CFLAGS_GAME := $(CFLAGS_BASE) -std=gnu11 -Wno-unused-variable -Wno-unused-but-set-variable -Wno-unused-label -fno-strict-aliasing
CFLAGS_PAL  := $(filter-out -O2,$(CFLAGS_BASE)) -O3 -std=gnu11 -Wall -Wextra

LDFLAGS     := $(ARCH) -specs=3dsx.specs -Wl,--wrap=main -Wl,--gc-sections
LIBS        := -L$(LIBCTRU)/lib -lcitro3d -lctru -lm

RUNTIME_SRCS := $(wildcard $(ROOT)/runtime/*.c)
RECOMP_SRCS  := $(wildcard $(RECOMP_DIR)/*.c)
OVL_SRCS     := $(wildcard $(RECOMP_DIR)/overlays/*.c)
PAL_SRCS     := $(wildcard src/*.c)

RUNTIME_OBJS := $(patsubst $(ROOT)/runtime/%.c,$(OBJ_DIR)/runtime/%.o,$(RUNTIME_SRCS))
RECOMP_OBJS  := $(patsubst $(RECOMP_DIR)/%.c,$(OBJ_DIR)/recomp/%.o,$(RECOMP_SRCS))
OVL_OBJS     := $(patsubst $(RECOMP_DIR)/overlays/%.c,$(OBJ_DIR)/overlays/%.o,$(OVL_SRCS))
PAL_OBJS     := $(patsubst src/%.c,$(OBJ_DIR)/pal/%.o,$(PAL_SRCS))
SHADER_OBJ   := $(OBJ_DIR)/gen/vshader_shbin.o
EXE_OBJ      := $(OBJ_DIR)/gen/slpm_exe.o

ifeq ($(HAS_VR),1)
VR_RECOMP_SRCS := $(wildcard $(VR_DIR)/*.c)
VR_OVL_SRCS    := $(wildcard $(VR_DIR)/overlays/*.c)
VR_RECOMP_OBJS := $(patsubst $(VR_DIR)/%.c,$(OBJ_DIR)/recomp_vr/%.o,$(VR_RECOMP_SRCS))
VR_OVL_OBJS    := $(patsubst $(VR_DIR)/overlays/%.c,$(OBJ_DIR)/overlays_vr/%.o,$(VR_OVL_SRCS))
VR_EXE_OBJ     := $(OBJ_DIR)/gen/slpm_vr_exe.o
else
VR_RECOMP_OBJS :=
VR_OVL_OBJS    :=
VR_EXE_OBJ     :=
endif

ALL_OBJS     := $(RUNTIME_OBJS) $(RECOMP_OBJS) $(OVL_OBJS) $(VR_RECOMP_OBJS) $(VR_OVL_OBJS) $(PAL_OBJS) $(SHADER_OBJ) $(EXE_OBJ) $(VR_EXE_OBJ)
DEPS         := $(RUNTIME_OBJS:.o=.d) $(RECOMP_OBJS:.o=.d) $(OVL_OBJS:.o=.d) $(VR_RECOMP_OBJS:.o=.d) $(VR_OVL_OBJS:.o=.d) $(PAL_OBJS:.o=.d)

TARGET_ELF   := $(BUILD_DIR)/$(TARGET_NAME).elf
TARGET_3DSX  := $(BUILD_DIR)/$(TARGET_NAME).3dsx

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

$(OBJ_DIR)/recomp/%.o: $(RECOMP_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -O2,$(CFLAGS_GAME)) -O3 -DPS1_INLINE_MEM -c $< -o $@

$(OBJ_DIR)/overlays/ovl_s08c.o: $(RECOMP_DIR)/overlays/ovl_s08c.c
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -O2,$(CFLAGS_GAME)) -O2 -DPS1_INLINE_MEM -c $< -o $@

$(OBJ_DIR)/overlays/ovl_s08cr.o: $(RECOMP_DIR)/overlays/ovl_s08cr.c
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -O2,$(CFLAGS_GAME)) -O2 -DPS1_INLINE_MEM -c $< -o $@

$(OBJ_DIR)/overlays/ovl_s11e.o: $(RECOMP_DIR)/overlays/ovl_s11e.c
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -O2,$(CFLAGS_GAME)) -O2 -DPS1_INLINE_MEM -c $< -o $@

$(OBJ_DIR)/overlays/ovl_s11g.o: $(RECOMP_DIR)/overlays/ovl_s11g.c
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -O2,$(CFLAGS_GAME)) -O2 -DPS1_INLINE_MEM -c $< -o $@

$(OBJ_DIR)/overlays/ovl_s14e.o: $(RECOMP_DIR)/overlays/ovl_s14e.c
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -O2,$(CFLAGS_GAME)) -O2 -DPS1_INLINE_MEM -c $< -o $@

$(OBJ_DIR)/overlays/%.o: $(RECOMP_DIR)/overlays/%.c
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -O2,$(CFLAGS_GAME)) -Os -c $< -o $@

$(OBJ_DIR)/recomp_vr/%.o: $(VR_DIR)/%.c
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -O2,$(CFLAGS_GAME)) -O3 -DPS1_INLINE_MEM -c $< -o $@

$(OBJ_DIR)/overlays_vr/%.o: $(VR_DIR)/overlays/%.c
	@mkdir -p $(dir $@)
	$(CC) $(filter-out -O2,$(CFLAGS_GAME)) -Os -c $< -o $@

$(OBJ_DIR)/pal/%.o: src/%.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS_PAL) -c $< -o $@

$(SHADER_OBJ): shaders/vshader.v.pica
	@mkdir -p $(dir $@)
	$(PICASSO) -o $(BUILD_DIR)/vshader.shbin $<
	$(BIN2S) $(BUILD_DIR)/vshader.shbin > $(BUILD_DIR)/vshader_shbin.s
	$(AS) $(ARCH) -c $(BUILD_DIR)/vshader_shbin.s -o $@

$(EXE_OBJ): $(EXE_SRC)
	@mkdir -p $(dir $@)
	$(BIN2S) $< > $(BUILD_DIR)/slpm_exe.s
	$(AS) $(ARCH) -c $(BUILD_DIR)/slpm_exe.s -o $@

$(VR_EXE_OBJ): $(VR_EXE_SRC)
	@mkdir -p $(dir $@)
	$(BIN2S) $< > $(BUILD_DIR)/slpm_vr_exe.s
	$(AS) $(ARCH) -c $(BUILD_DIR)/slpm_vr_exe.s -o $@

clean:
	rm -rf $(BUILD_DIR)

-include $(DEPS)
