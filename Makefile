CC ?= cc
PACKAGES = gtk+-3.0 libcurl json-c
CPPFLAGS += $(shell pkg-config --cflags $(PACKAGES))
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Wpedantic
LDLIBS += $(shell pkg-config --libs $(PACKAGES))

.PHONY: all clean
all: sgr-rustikcg

sgr-rustikcg: src/main.o src/api.o
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

src/main.o src/api.o: src/api.h

clean:
	$(RM) sgr-rustikcg src/main.o src/api.o
