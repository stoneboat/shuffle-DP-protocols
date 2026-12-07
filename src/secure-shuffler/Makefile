CXX ?= c++
CXXFLAGS ?= -O2 -Wall -Wextra -Wpedantic
PKG_CONFIG ?= pkg-config

SODIUM_CFLAGS = $(shell $(PKG_CONFIG) --cflags libsodium)
SODIUM_LIBS = $(shell $(PKG_CONFIG) --libs libsodium)

.PHONY: all test clean
all: bin/test

bin/test: test.cpp crypto.h shuffler.h Makefile
	@$(PKG_CONFIG) --exists libsodium || { echo "libsodium development files required (see README.md)" >&2; exit 1; }
	mkdir -p bin
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -std=c++17 $(SODIUM_CFLAGS) test.cpp -o $@ $(LDFLAGS) $(SODIUM_LIBS) $(LDLIBS)

test: bin/test
	./bin/test

clean:
	$(RM) bin/test
