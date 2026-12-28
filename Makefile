CFLAGS ?= -O2 -g
CFLAGS += -Wall -Wextra

all: out/ev3-apt-filter out/boot-progress.cpio

out/%: src/%.c
	mkdir -p out
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $<

install: all
	install -D -m 755 out/ev3-apt-filter $(DESTDIR)/usr/libexec/ev3-apt-filter
	install -D -m 644 out/boot-progress.cpio $(DESTDIR)/usr/lib/ev3-config/boot-progress.cpio
	install -D -m 755 out/initramfs/init $(DESTDIR)/usr/libexec/ev3-boot-progress
	install -D -m 644 apt/hidden-packages $(DESTDIR)/usr/share/ev3-config/hidden-packages

clean:
	rm -rf out

out/ev3-boot-progress: src/boot-logo.xbm src/font-6x10.h src/help-qr.xbm
# U-Boot has to load this, so use musl, which is much smaller than glibc. musl has no
# kernel headers, so it needs the normal ones.
MUSL_TARGET ?= $(shell $(CC) -print-multiarch | sed s/gnu/musl/)
out/ev3-boot-progress: CFLAGS += -Os -specs /usr/lib/$(MUSL_TARGET)/musl-gcc.specs \
	-idirafter /usr/include -idirafter /usr/include/$(shell $(CC) -print-multiarch)
out/ev3-boot-progress: LDFLAGS += -static

# initramfs with only one file, /init
out/boot-progress.cpio: out/ev3-boot-progress
	mkdir -p out/initramfs
	$(shell $(CC) -print-prog-name=strip) -o out/initramfs/init $<
	cd out/initramfs && echo init | cpio -o -H newc -R 0:0 --reproducible > ../boot-progress.cpio

.PHONY: all install clean
