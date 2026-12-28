# zc - the Zarc compiler
#
#   make            build dist/zc
#   make test       run the test suite
#   make install    install zc and zarc to $(PREFIX)/bin   (default PREFIX: ~/.local, no sudo needed)
#   make uninstall
#   make armv7      cross-build a static 32-bit ARM binary into dist-armv7/ (needs arm-linux-gnueabihf-gcc)
#   make clean      remove dist/ and dist-armv7/
#
#   STATIC=1        link statically (portable Linux binary)

CC     ?= cc
CFLAGS ?= -std=c11 -Wall -Wextra -O2
PREFIX ?= $(HOME)/.local
LDFLAGS ?=
ifdef STATIC
LDFLAGS += -static
endif
DIST   := dist
BIN    := $(DIST)/zc

SRC := metal/main.c metal/util.c metal/lexer.c metal/parser.c metal/checker.c metal/codegen.c

all: $(BIN)

# The runtime header is embedded in the binary as a C string, so an installed zc is one file.
$(DIST)/zarc_rt_embed.h: metal/runtime/zarc_rt.h
	@mkdir -p $(DIST)
	awk 'BEGIN { print "static const char zarc_rt_source[] =" } \
	     { gsub(/\\/, "\\\\"); gsub(/"/, "\\\""); print "\"" $$0 "\\n\"" } \
	     END { print ";" }' $< > $@

$(BIN): $(SRC) metal/zarc.h $(DIST)/zarc_rt_embed.h
	$(CC) $(CFLAGS) -D_POSIX_C_SOURCE=200809L -Imetal -I$(DIST) -o $@ $(SRC) $(LDFLAGS)
	ln -sf zc $(DIST)/zarc

test: $(BIN)
	sh tests/run.sh

install: $(BIN)
	install -d "$(DESTDIR)$(PREFIX)/bin"
	install -m 755 $(BIN) "$(DESTDIR)$(PREFIX)/bin/zc"
	ln -sf zc "$(DESTDIR)$(PREFIX)/bin/zarc"
	@echo "installed: $(DESTDIR)$(PREFIX)/bin/zc and zarc"

uninstall:
	rm -f "$(DESTDIR)$(PREFIX)/bin/zc" "$(DESTDIR)$(PREFIX)/bin/zarc"

armv7:
	$(MAKE) CC=arm-linux-gnueabihf-gcc STATIC=1 DIST=dist-armv7 dist-armv7/zc

clean:
	rm -rf dist dist-armv7

.PHONY: all test install uninstall clean armv7
