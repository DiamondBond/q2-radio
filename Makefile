# Internet Radio for the Shanling Q2. `make` builds the card app into dist/.radio/ and
# dist/radio.zip (needs the Q2 sysroot and a Q2 Pod rootfs for the device's libcurl, see README);
# `make check` runs the host checks under ASan and UBSan, and `make check-q2` starts the Q2's
# binary under qemu against the Q2's own libraries.
SYSROOT ?= $(HOME)/.cache/q2/sysroot
# The last by version of Q2 Pod's builds: the highest release's, or a dev build's without one.
ROOTFS ?= $(shell ls $(HOME)/git/q2/q2-pod/dist/*/rootfs.squashfs \
                     $(HOME)/git/q2/q2-pod/dist/*/build/rootfs.squashfs 2>/dev/null | sort -V | tail -n 1)
VERSION := $(shell cat VERSION)
CC_Q2 = clang -D_GNU_SOURCE --target=mipsel-linux-gnu --sysroot=$(SYSROOT) -march=mips32r2 -mabi=32 -mfp64 -mnan=2008 -mabs=2008
CFLAGS = -std=gnu11 -O2 -Wall -Wextra -Werror -Wno-unused-parameter -fno-strict-aliasing -DVERSION='"$(VERSION)"'
LDFLAGS_Q2 = -m elf32ltsmip -e __start --dynamic-linker /lib/ld-linux-mipsn8.so.1 --image-base=0x400000 -z noexecstack \
             --hash-style=sysv --build-id=none -s
HOST_CFLAGS = -std=gnu11 -O1 -g -Wall -Wextra -Wno-unused-parameter -D_GNU_SOURCE -DHOST -fsanitize=address,undefined \
              -DVERSION='"$(VERSION)"'
DIST = dist/.radio
FILES = q2app run icon.png icon-40.png
# The Q2's own libcurl, linked as it has it: its TLS comes with it, so none is bundled. What it
# needs in turn is there only for qemu (check-q2).
CURL = build/rootfs/usr/lib/libcurl.so.4
# The Q2's binary on this computer: qemu's user mode with a CPU that has the Q2's NaNs and FPU,
# over the Q2's libraries, every symbol bound at the start so that one the Q2 lacks fails here.
QEMU = qemu-mipsel-static -cpu P5600 -L $(CURDIR)/build/q2root -E LD_BIND_NOW=1

all: dist/radio.zip

$(CURL):
	@test -f "$(ROOTFS)" || { echo "No rootfs: make ROOTFS=path/to/rootfs.squashfs (a Q2 Pod build's)"; exit 1; }
	unsquashfs -q -f -d build/rootfs "$(ROOTFS)" usr/lib >/dev/null

build/q2/%.o: src/%.c VERSION
	@mkdir -p build/q2
	$(CC_Q2) $(CFLAGS) -c $< -o $@
$(DIST)/q2-radio: build/q2/radio.o build/q2/crt-q2.o $(CURL)
	@mkdir -p $(DIST)
	ld.lld $(LDFLAGS_Q2) -o $@ $(filter %.o,$^) $(SYSROOT)/lib/libc.so.6 $(SYSROOT)/lib/libgcc_s.so.1 $(CURL) \
	    $(SYSROOT)/lib/ld-linux-mipsn8.so.1
$(FILES:%=$(DIST)/%): $(DIST)/%: %
	@mkdir -p $(DIST)
	cp $< $@
dist/radio.zip: $(DIST)/q2-radio $(FILES:%=$(DIST)/%)
	chmod 755 $(DIST)/run $(DIST)/q2-radio
	cd dist && rm -f radio.zip && zip -qX radio.zip .radio/q2-radio $(FILES:%=.radio/%)
	@ls -l $@

build/host/check: tests/check.c src/radio.c VERSION
	@mkdir -p build/host
	cc $(HOST_CFLAGS) -o $@ tests/check.c -lcurl
check: build/host/check
	sh -n run
	./build/host/check

build/q2root: $(CURL)
	@mkdir -p build/q2root/usr
	ln -sfn $(SYSROOT)/lib build/q2root/lib
	ln -sfn $(CURDIR)/build/rootfs/usr/lib build/q2root/usr/lib
check-q2: $(DIST)/q2-radio build/q2root
	test "$$($(QEMU) $(DIST)/q2-radio --version)" = "$(VERSION)"

clean:
	rm -rf build dist
.PHONY: all check check-q2 clean
