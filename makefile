VERSION ?= dev
CC = gcc
CFLAGS = -g -O2 -W -Wall -I. -DPACKAGE_VERSION=\"$(VERSION)\"
LDFLAGS =
LIBS = -lutil

UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
  STATIC_FLAG =
else
  STATIC_FLAG = -static
endif
# FreeBSD comes with clang, as cc.
ifeq ($(UNAME_S),FreeBSD)
  CC = cc
endif

OBJ = attach.o master.o term.o atch.o
SRC = attach.c master.c term.c atch.c

IMAGE = atch-builder
BUILDDIR ?= .

PREFIX ?= /usr/local
BINDIR ?= $(PREFIX)/bin
MANDIR ?= $(PREFIX)/share/man
COMPLETIONDIR ?= $(PREFIX)/share/bash-completion/completions

archs = amd64 arm64
arch ?= $(shell arch)

atch: $(OBJ)
	$(CC) -o $(BUILDDIR)/$@ $(STATIC_FLAG) $(LDFLAGS) $(OBJ) $(LIBS)

atch.1.md: README.md scripts/readme2man.sh
	bash scripts/readme2man.sh $< > $@

atch.1: atch.1.md
	pandoc --standalone -t man $< -o $@

man: atch.1

# The manual page needs pandoc, so it is only installed if "make man" was run.
.PHONY: install
install: atch
	install -d "$(DESTDIR)$(BINDIR)" "$(DESTDIR)$(COMPLETIONDIR)"
	install -m 755 "$(BUILDDIR)/atch" "$(DESTDIR)$(BINDIR)/atch"
	install -m 644 completions/atch.bash "$(DESTDIR)$(COMPLETIONDIR)/atch"
	if [ -f atch.1 ]; then \
		install -d "$(DESTDIR)$(MANDIR)/man1" && \
		install -m 644 atch.1 "$(DESTDIR)$(MANDIR)/man1/atch.1"; \
	fi

.PHONY: uninstall
uninstall:
	rm -f "$(DESTDIR)$(BINDIR)/atch" "$(DESTDIR)$(COMPLETIONDIR)/atch" \
		"$(DESTDIR)$(MANDIR)/man1/atch.1"

clean:
	rm -f atch $(OBJ) *.1.md *.c~

.PHONY: fmt
fmt:
	docker run --rm -v "$$PWD":/src -w /src alpine:latest sh -c "apk add --no-cache indent && indent -linux $(SRCS) && indent -linux $(SRCS)"

.PHONY: fmt-all
fmt-all:
	$(MAKE) fmt SRCS="*.c"


attach.o: ./attach.c ./atch.h config.h
master.o: ./master.c ./atch.h config.h
term.o: ./term.c ./atch.h config.h
atch.o: ./atch.c ./atch.h config.h

.PHONY: build-image
build-image:
	docker build -t $(IMAGE):$(arch) --platform linux/$(arch) -f build.dockerfile .

build-docker: build-image
	$(MAKE) clean
	docker run --rm -v "$$PWD":/src -e VERSION=$(VERSION) -w /src \
		--platform linux/$(arch) $(IMAGE):$(arch) ./build.sh

.PHONY: test
test: build-docker
	docker run --rm -v "$$PWD":/src \
		--platform linux/$(arch) $(IMAGE):$(arch) \
		sh /src/tests/test.sh /src/build/atch

.PHONY: release
release: man $(archs) release-freebsd

# One binary for Apple silicon and Intel. This needs the Xcode command line tools,
# so releases can only be built on macOS.
MACOS_VERSION_MIN = 11.0

.PHONY: macos
macos:
	mkdir -p release/macos
	cc $(CFLAGS) -g0 -arch arm64 -arch x86_64 \
		-mmacosx-version-min=$(MACOS_VERSION_MIN) \
		-o release/macos/atch $(LDFLAGS) $(SRC) $(LIBS)
	strip release/macos/atch
	codesign --force --sign - release/macos/atch

ifeq ($(UNAME_S),Darwin)
release: release-macos
endif

.PHONY: release-macos
release-macos: man macos
	export COPYFILE_DISABLE=true; \
	tar --no-xattrs -czf ./release/atch-macos-universal.tgz README.md LICENSE atch.1 completions/atch.bash -C ./release/macos atch

# Static binaries for FreeBSD, cross-compiled in a container.
freebsd_archs = amd64 arm64

.PHONY: freebsd
freebsd:
	docker build -t $(IMAGE):freebsd -f freebsd.dockerfile .
	docker run --rm -v "$$PWD":/src -w /src $(IMAGE):freebsd \
		make VERSION=$(VERSION) $(freebsd_archs:%=freebsd-%)

# These run in the container.
freebsd-amd64: freebsd_cpu = x86_64
freebsd-arm64: freebsd_cpu = aarch64
.PHONY: $(freebsd_archs:%=freebsd-%)
$(freebsd_archs:%=freebsd-%):
	mkdir -p release/$@
	clang --target=$(freebsd_cpu)-unknown-freebsd$$FREEBSD \
		--sysroot=/freebsd/$(@:freebsd-%=%) -fuse-ld=lld \
		$(CFLAGS) -g0 -static -s -o release/$@/atch $(LDFLAGS) $(SRC) $(LIBS)

.PHONY: release-freebsd
release-freebsd: man freebsd
	export COPYFILE_DISABLE=true; \
	for arch in $(freebsd_archs); do \
		tar --no-xattrs -czf ./release/atch-freebsd-$$arch.tgz README.md LICENSE atch.1 completions/atch.bash -C ./release/freebsd-$$arch atch || exit 1; \
	done

$(archs):
	mkdir -p release
	$(MAKE) build-docker arch=$@ VERSION=$(VERSION)
	export COPYFILE_DISABLE=true; \
	tar --no-xattrs -czf ./release/atch-linux-$@.tgz README.md LICENSE atch.1 completions/atch.bash -C ./build atch; \
