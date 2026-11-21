
ifeq ($(origin CC),default)
CC := gcc
endif
BUILD   ?= release
TARGET  := mysh

STD := $(shell $(CC) -std=c23 -E -x c /dev/null >/dev/null 2>&1 && echo c23 || echo c2x)

CPPFLAGS := -D_POSIX_C_SOURCE=200809L
CFLAGS   := -std=$(STD) -Wall -Wextra
LDFLAGS  :=

ifeq ($(BUILD),debug)
CFLAGS  += -g -O0 -fsanitize=address,undefined -fno-omit-frame-pointer
LDFLAGS += -fsanitize=address,undefined
else
CFLAGS  += -O2 -g
endif

SRCDIR := src
OBJDIR := build/$(BUILD)-$(notdir $(CC))
SRCS   := $(wildcard $(SRCDIR)/*.c)
OBJS   := $(SRCS:$(SRCDIR)/%.c=$(OBJDIR)/%.o)
DEPS   := $(OBJS:.o=.d)

FLAVOR := build/flavor
$(shell mkdir -p build; echo "$(BUILD) $(CC)" | cmp -s - $(FLAVOR) || echo "$(BUILD) $(CC)" > $(FLAVOR))

.PHONY: all debug clean

all: $(TARGET)

debug:
	$(MAKE) BUILD=debug

$(TARGET): $(OBJS) $(FLAVOR)
	$(CC) $(CFLAGS) $(OBJS) $(LDFLAGS) -o $@

$(OBJDIR)/%.o: $(SRCDIR)/%.c | $(OBJDIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@

$(OBJDIR):
	mkdir -p $@

clean:
	rm -rf build $(TARGET)

-include $(DEPS)
