SHELL := /bin/bash
SYSROOT ?= $(CURDIR)/.build/sysroot/usr
INC := $(SYSROOT)/include
LIB := $(SYSROOT)/lib/x86_64-linux-gnu
OBJ := .build/obj
CPPFLAGS += -I$(INC) -I$(INC)/x86_64-linux-gnu -I$(INC)/openjpeg-2.5 -I$(INC)/jxrlib -Inative -D__ANSI__ -DDISABLE_PERF_MEASUREMENT
CFLAGS += -std=gnu11 -O2 -Wall -Wextra -fPIC -ffunction-sections -fdata-sections -fstack-protector-strong -D_FORTIFY_SOURCE=2
SOURCES := native/support.c native/platform.c native/standard.c native/avif.c native/webp.c native/jp2.c native/jxr.c
OBJECTS := $(patsubst native/%.c,$(OBJ)/%.o,$(SOURCES))
CODECS := avif aom dav1d webpdemux webp sharpyuv openjp2 jxrglue jpegxr jpeg png16 z
LOCAL_RUST := $(CURDIR)/.build/rustpkgs
ifneq ($(wildcard $(LOCAL_RUST)/libstd-rust-dev/root/usr/lib/rustlib),)
RUSTC ?= $(LOCAL_RUST)/rustc/root/usr/bin/rustc
RUSTFLAGS ?= --sysroot $(LOCAL_RUST)/libstd-rust-dev/root/usr
export LD_LIBRARY_PATH := $(LOCAL_RUST)/libstd-rust-1.75/root/usr/lib/x86_64-linux-gnu:$(LOCAL_RUST)/libllvm17t64/root/usr/lib/x86_64-linux-gnu$(if $(LD_LIBRARY_PATH),:$(LD_LIBRARY_PATH))
endif
RUSTC ?= rustc
RUSTFLAGS ?=
BIN ?= dist/ctkimg
.PHONY: all test
all: $(BIN)
$(OBJ)/%.o: native/%.c $(wildcard native/*.h)
	@mkdir -p $(OBJ)
	$(CC) $(CPPFLAGS) $(CFLAGS) -c $< -o $@
$(OBJ)/libctk.a: $(OBJECTS)
	$(AR) rcs $@ $^
$(BIN): src/main.rs src/meta.rs $(OBJ)/libctk.a Makefile $(foreach lib,$(CODECS),$(LIB)/lib$(lib).a)
	@mkdir -p $(dir $@)
	$(RUSTC) --edition=2021 --crate-name ctkimg -C opt-level=3 -C panic=abort -C strip=symbols -C target-feature=+crt-static $(RUSTFLAGS) $< -L native=$(OBJ) -L native=$(LIB) -l static=ctk $(foreach lib,$(CODECS),-l static=$(lib)) -C link-arg=-lm -C link-arg=-lpthread -C link-arg=-lstdc++ -o $@.new
	@if readelf -d $@.new | grep -q NEEDED || readelf -l $@.new | grep -q INTERP; then printf 'Not a standalone binary\n' >&2; exit 1; fi
	chmod 0755 $@.new
	mv $@.new $@
$(OBJ)/jp2-close-test: tests/jp2-close.c $(OBJ)/jp2.o $(OBJ)/support.o $(OBJ)/platform.o $(LIB)/libopenjp2.a
	$(CC) $(CPPFLAGS) $(CFLAGS) $^ -Wl,--wrap=fclose -lm -pthread -o $@
test: $(BIN) $(OBJ)/jp2-close-test
	python3 -I tests/smoke.py $(BIN) $(OBJ)/jp2-close-test
