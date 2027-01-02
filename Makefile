CXX      ?= g++
CXXFLAGS ?= -std=c++20 -Wall -Wextra -Werror -I.
SRCS     := compiler/diagnostics/diagnostics.cpp \
            compiler/lexer/lexer.cpp \
            compiler/ast/ast.cpp \
            compiler/parser/parser.cpp \
            compiler/semantic/modules.cpp \
            compiler/semantic/resolver.cpp \
            compiler/ownership/ownership.cpp \
            compiler/mir/mir.cpp \
            compiler/mir/analysis.cpp \
            compiler/mir/lower.cpp \
            compiler/mir/opt.cpp \
            compiler/backend/c99_backend.cpp \
            compiler/backend/mir_c99_backend.cpp \
            compiler/backend/native_target.cpp \
            compiler/backend/x86_64_backend.cpp \
            compiler/backend/aarch64_backend.cpp \
            compiler/backend/aarch64_emitter.cpp \
            compiler/backend/aarch64_codegen.cpp \
            compiler/backend/aarch64_runtime.cpp \
            compiler/tooling/tooling.cpp \
            compiler/driver/main.cpp

BUILD    := build
RIME     := $(BUILD)/rime
RIME_SAN := $(BUILD)/rime-san
PREFIX   ?= /usr/local
BINDIR   ?= $(PREFIX)/bin

.PHONY: all san test install clean

all: $(RIME)

san: $(RIME_SAN)

$(BUILD):
	mkdir -p $(BUILD)

$(RIME): $(SRCS) | $(BUILD)
	$(CXX) $(CXXFLAGS) -O2 $(SRCS) -o $(RIME)

$(RIME_SAN): $(SRCS) | $(BUILD)
	$(CXX) $(CXXFLAGS) -O1 -g -fsanitize=address,undefined -fno-omit-frame-pointer $(SRCS) -o $(RIME_SAN)

test: $(RIME) $(RIME_SAN)
	bash tests/run_tests.sh

install: $(RIME)
	install -d "$(DESTDIR)$(BINDIR)"
	install -m 0755 $(RIME) "$(DESTDIR)$(BINDIR)/rime"

clean:
	rm -rf $(BUILD)
