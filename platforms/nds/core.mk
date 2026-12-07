# Build the shared runtime and retail game core with the same ARM9 settings.
CC := arm-none-eabi-gcc
CXX := arm-none-eabi-g++
AR := arm-none-eabi-gcc-ar
OUT ?= build/resident
OPT ?= -Os
SOURCES := $(shell cat sources.txt)
CFLAGS := -mthumb -mcpu=arm946e-s+nofp -specs=$(BLOCKSDS)/sys/crts/ds_arm9.specs \
          $(OPT) -std=gnu11 -ffunction-sections -fdata-sections \
          $(SNESDS_RUNTIME_DEFS) -DSNESRECOMP_ROM_PAGING=1 -DARDS_STOCK_RAM=1 \
          -DAR_STOCK_US=1 -DAR_EXPLICIT_RDNMI_SITES=1 -DAR_PLATFORM_COROUTINE=1 \
          -Igen -Isrc -Irecomp -Ithird_party/stb -Iport -Isnesds/include \
          -Iruntime/include -Iruntime/src -Iruntime/src/core -Iruntime/src/runner \
          -Iruntime/src/snes -Iruntime/src/support -Iruntime/src/snes/accuracy/include
CXXFLAGS := $(filter-out -std=gnu11,$(CFLAGS)) -std=gnu++20 -fno-exceptions -fno-rtti
OBJECTS := $(addprefix $(OUT)/,$(patsubst %.cpp,%.o,$(SOURCES:.c=.o)))

$(OUT)/libarcore.a: $(OBJECTS)
	@$(AR) rcs $@ $^

$(OUT)/%.o: %.c
	@mkdir -p $(@D)
	@$(CC) $(CFLAGS) -c $< -o $@

$(OUT)/%.o: %.cpp
	@mkdir -p $(@D)
	@$(CXX) $(CXXFLAGS) -c $< -o $@
