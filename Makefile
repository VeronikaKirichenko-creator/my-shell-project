# Сборка командного интерпретатора mysh.
#
#   make            — обычная сборка (-O2)
#   make debug      — сборка с -g -fsanitize=address,undefined
#   make clean      — удаление артефактов сборки
#   make CC=clang   — сборка компилятором clang
#
# Объектные файлы каждой конфигурации лежат в своём каталоге build/<вид>-<компилятор>,
# итоговый исполняемый файл всегда называется ./mysh.

# У make есть встроенное значение CC=cc; по умолчанию берём gcc.
ifeq ($(origin CC),default)
CC := gcc
endif
BUILD   ?= release
TARGET  := mysh

# Стандарт C23. GCC до версии 14 знает его только как -std=c2x.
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

# Файл-метка с видом последней сборки: при смене вида ./mysh перелинкуется.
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
