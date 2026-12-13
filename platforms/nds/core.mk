# Build the shared runtime and retail game core with the same ARM9 settings.
CC := arm-none-eabi-gcc
CXX := arm-none-eabi-g++
AR := arm-none-eabi-gcc-ar
OUT ?= build/resident
OPT ?= -Os
ISA := -mthumb
OBJECT_OPT = $(OPT)
SOURCES := $(shell cat sources.txt)
CFLAGS = $(ISA) -mcpu=arm946e-s+nofp -specs=$(BLOCKSDS)/sys/crts/ds_arm9.specs \
          $(OBJECT_OPT) -std=gnu11 -ffunction-sections -fdata-sections \
          $(SNESDS_RUNTIME_DEFS) -DSNESRECOMP_ROM_PAGING=1 \
          -DAR_STOCK_US=1 -DAR_EXPLICIT_RDNMI_SITES=1 -DAR_PLATFORM_COROUTINE=1 \
          -Igen -Isrc -Irecomp -Ithird_party/stb -Iport -Isnesds/include \
          -Iruntime/include -Iruntime/src -Iruntime/src/core -Iruntime/src/runner \
          -Iruntime/src/snes -Iruntime/src/support -Iruntime/src/snes/accuracy/include
CXXFLAGS = $(filter-out -std=gnu11,$(CFLAGS)) -std=gnu++20 -fno-exceptions -fno-rtti
OBJECTS := $(addprefix $(OUT)/,$(patsubst %.cpp,%.o,$(SOURCES:.c=.o)))

ifeq ($(OUT),build/resident)
# Keep the hot runtime in ARM state. Its object code also supplies the
# sections copied into ITCM, so those objects need native code before linking.
ARM9_HOT := src/core/cpu_state.c src/core/call_boundary.c src/core/common_cpu_infra.c \
            src/core/paired_tail.c src/core/return_boundary.c \
            src/runner/runner_ppu_services.c src/snes/ppu.c src/snes/snes.c
HOT_OBJECTS := $(addprefix $(OUT)/runtime/,$(ARM9_HOT:.c=.o))
$(HOT_OBJECTS): ISA := -marm
$(HOT_OBJECTS): OBJECT_OPT := -O2 -fno-lto
endif

.DEFAULT_GOAL := $(OUT)/libarcore.a

$(OUT)/libarcore.a: $(OBJECTS)
	@$(AR) rcs $@ $^

$(OUT)/%.o: %.c
	@mkdir -p $(@D)
	@$(CC) $(CFLAGS) -c $< -o $@

$(OUT)/%.o: %.cpp
	@mkdir -p $(@D)
	@$(CXX) $(CXXFLAGS) -c $< -o $@
