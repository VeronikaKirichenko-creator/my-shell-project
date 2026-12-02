

#   make            — обычная сборка (-O2)
#   make debug      — сборка с -g -fsanitize=address,undefined
#   make clean      — удаление артефактов сборки
#   make test       — сборка и прогон тестов (сравнение с bash)
#   make CC=clang   — сборка компилятором clang
#   make format     — оформить код по .clang-format
#   make check      — проверить оформление (clang-format --dry-run --Werror)
#   make tidy       — статический анализ по .clang-tidy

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
CFLAGS  += -O2
endif

SRCDIR := src
OBJDIR := build/$(BUILD)-$(notdir $(CC))
SRCS   := $(wildcard $(SRCDIR)/*.c)
OBJS   := $(SRCS:$(SRCDIR)/%.c=$(OBJDIR)/%.o)
DEPS   := $(OBJS:.o=.d)

# Файл-метка с видом последней сборки: при смене вида ./mysh перелинкуется.
FLAVOR := build/flavor
$(shell mkdir -p build; echo "$(BUILD) $(CC)" | cmp -s - $(FLAVOR) || echo "$(BUILD) $(CC)" > $(FLAVOR))

CLANG_FORMAT ?= clang-format
CLANG_TIDY   ?= clang-tidy
HDRS := $(wildcard $(SRCDIR)/*.h)

.PHONY: all debug test clean format check tidy

all: $(TARGET)

debug:
	$(MAKE) BUILD=debug

$(TARGET): $(OBJS) $(FLAVOR)
	$(CC) $(CFLAGS) $(OBJS) $(LDFLAGS) -o $@

$(OBJDIR)/%.o: $(SRCDIR)/%.c | $(OBJDIR)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@

$(OBJDIR):
	mkdir -p $@

test: $(TARGET)
	tests/run_tests.sh ./$(TARGET)

clean:
	rm -rf build $(TARGET)

format:
	$(CLANG_FORMAT) -i $(SRCS) $(HDRS)

check:
	$(CLANG_FORMAT) --dry-run --Werror $(SRCS) $(HDRS)

# флаги те же, что при сборке; -std=c2x понимают и версии clang до 18 (c23 - только с 18)
tidy:
	$(CLANG_TIDY) --quiet $(SRCS) -- $(CPPFLAGS) -std=c2x

-include $(DEPS)
