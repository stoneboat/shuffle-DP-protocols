CXX ?= c++
CXXFLAGS ?= -O2 -Wall -Wextra -Wpedantic
PKG_CONFIG ?= pkg-config

SODIUM_CFLAGS = $(shell $(PKG_CONFIG) --cflags libsodium)
SODIUM_LIBS = $(shell $(PKG_CONFIG) --libs libsodium)

.PHONY: all test benchmark clean
all: bin/test

bin/test: test.cpp crypto.h shuffler.h Makefile
	@$(PKG_CONFIG) --atleast-version=1.0.19 libsodium || { echo "libsodium >= 1.0.19 development files required (see README.md)" >&2; exit 1; }
	mkdir -p bin
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -std=c++17 -pthread $(SODIUM_CFLAGS) test.cpp -o $@ $(LDFLAGS) $(SODIUM_LIBS) $(LDLIBS)

benchmark: bin/benchmark

bin/benchmark: benchmark.cpp crypto.h shuffler.h Makefile
	@$(PKG_CONFIG) --atleast-version=1.0.19 libsodium || { echo "libsodium >= 1.0.19 development files required (see README.md)" >&2; exit 1; }
	mkdir -p bin
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) -std=c++17 -pthread $(SODIUM_CFLAGS) benchmark.cpp -o $@ $(LDFLAGS) $(SODIUM_LIBS) $(LDLIBS)

test: bin/test
	./bin/test

clean:
	$(RM) bin/test bin/benchmark
