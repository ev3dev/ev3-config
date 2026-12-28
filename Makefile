CFLAGS ?= -O2 -g
CFLAGS += -Wall -Wextra

all: out/ev3-apt-filter

out/%: src/%.c
	mkdir -p out
	$(CC) $(CPPFLAGS) $(CFLAGS) $(LDFLAGS) -o $@ $<

install: all
	install -D -m 755 out/ev3-apt-filter $(DESTDIR)/usr/libexec/ev3-apt-filter
	install -D -m 644 apt/hidden-packages $(DESTDIR)/usr/share/ev3-config/hidden-packages

clean:
	rm -rf out

.PHONY: all install clean
