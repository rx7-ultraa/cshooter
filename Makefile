CC      = gcc
CFLAGS  ?= -O2 -Wall -Wextra
BINDIR  ?= $(HOME)/.local/bin

.PHONY: all install uninstall clean

all: cshooter

cshooter: cshooter.c
	$(CC) $(CFLAGS) -o $@ $<

install: cshooter
	install -Dm755 cshooter $(BINDIR)/cshooter
	@case ":$$PATH:" in \
	  *":$(BINDIR):"*) echo "Installed. Type: cshooter" ;; \
	  *) echo "Installed, but $(BINDIR) is not in your PATH." ;; \
	esac

uninstall:
	rm -f $(BINDIR)/cshooter

clean:
	rm -f cshooter
