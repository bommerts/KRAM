CC      ?= gcc
PREFIX  ?= /usr
DESTDIR ?=

CFLAGS  ?= -O2 -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare
ALL_CFLAGS := $(CFLAGS) -std=c17 -pthread -D_GNU_SOURCE -D_FILE_OFFSET_BITS=64 \
              -Iinclude -Ivendor/blake3 \
              -DBLAKE3_NO_AVX512 -DBLAKE3_NO_AVX2 -DBLAKE3_NO_SSE41 -DBLAKE3_NO_SSE2
LDFLAGS ?=
LDLIBS  := -lz -lzstd -llzma -lm -ldl -lpthread

CORE_SRCS := \
	csrc/archive.c \
	csrc/backend.c \
	csrc/bench.c \
	csrc/dedup.c \
	csrc/detector.c \
	csrc/format.c \
	csrc/main.c \
	csrc/rans.c \
	csrc/util.c \
	csrc/formats/fmt_arj.c \
	csrc/formats/fmt_common.c \
	csrc/formats/fmt_rar.c \
	csrc/formats/fmt_zip.c \
	csrc/transforms/transforms.c \
	csrc/transforms/tx_deflate.c \
	csrc/transforms/tx_delta.c \
	csrc/transforms/tx_jpeg.c \
	csrc/transforms/tx_pe_x64.c \
	csrc/transforms/tx_png_bmp.c \
	csrc/transforms/tx_tabular.c \
	csrc/transforms/tx_wav_float.c \
	csrc/transforms/tx_xml.c \
	csrc/neural/bpe.c \
	csrc/neural/cuda_neural.c \
	csrc/neural/safetensors.c \
	vendor/blake3/blake3.c \
	vendor/blake3/blake3_dispatch.c \
	vendor/blake3/blake3_portable.c

OBJDIR := obj/linux
OBJS   := $(patsubst %.c,$(OBJDIR)/%.o,$(CORE_SRCS))

.PHONY: all clean install test deb

all: kram

kram: $(OBJS)
	$(CC) $(CFLAGS) -pthread $(LDFLAGS) -o $@ $(OBJS) $(LDLIBS)

$(OBJDIR)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(ALL_CFLAGS) -c -o $@ $<

install: kram
	install -Dm755 kram $(DESTDIR)$(PREFIX)/bin/kram
	install -Dm644 packaging/deb/kram.1 $(DESTDIR)$(PREFIX)/share/man/man1/kram.1
	install -Dm644 packaging/deb/kram-archiver.xml $(DESTDIR)$(PREFIX)/share/mime/packages/kram-archiver.xml
	install -Dm644 README.md $(DESTDIR)$(PREFIX)/share/doc/kram-archiver/README.md

test: kram
	@set -e; \
	TMP=$$(mktemp -d); \
	trap 'rm -rf "$$TMP"' EXIT; \
	mkdir -p "$$TMP/src/sub"; \
	printf 'Hello KRAM archiver on Linux!\n%.0s' $$(seq 1 200) > "$$TMP/src/prose.txt"; \
	printf '{"id":1,"name":"alpha","v":100}\n{"id":2,"name":"beta","v":101}\n' > "$$TMP/src/sub/data.ndjson"; \
	./kram --version; \
	for ext in kram krm zip rar arj; do \
		./kram pack "$$TMP/src" "$$TMP/test.$$ext" --mode balanced; \
		./kram verify "$$TMP/test.$$ext"; \
		./kram info "$$TMP/test.$$ext" > /dev/null; \
		mkdir -p "$$TMP/out_$$ext"; \
		./kram unpack "$$TMP/test.$$ext" "$$TMP/out_$$ext"; \
		diff -r "$$TMP/src" "$$TMP/out_$$ext"; \
	done; \
	./kram convert "$$TMP/test.zip" "$$TMP/converted.kram" --mode max; \
	./kram verify "$$TMP/converted.kram"; \
	echo "ALL LINUX FORMAT TESTS PASSED!"

deb:
	bash packaging/deb/build_deb.sh

clean:
	rm -rf $(OBJDIR) kram
