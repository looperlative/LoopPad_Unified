PKG_CONFIG ?= pkg-config
CFLAGS ?= -O2

looppad-midi-router.so: looppad-midi-router.c
	$(CC) $(CFLAGS) -std=gnu11 -Wall -Wextra -fPIC -shared \
		$(shell $(PKG_CONFIG) --cflags jack) -o $@ $< \
		$(LDFLAGS) $(shell $(PKG_CONFIG) --libs jack) -lpthread

clean:
	rm -f looppad-midi-router.so
