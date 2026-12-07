CXX ?= g++
CXXFLAGS ?= -O2
MCL_DIR ?= $(abspath ../../utils/mcl/install)
EMP_DIR ?= $(abspath ../../utils/emp-tool/install)
PKG_CONFIG ?= pkg-config

NETWORK_DIR := ../../are-protocol-network
ARE_DIR := ../../are-protocol
BIN_DIR := ../bin/integration
TARGETS := $(addprefix $(BIN_DIR)/,client evaluator relay)
SODIUM_CFLAGS := $(shell $(PKG_CONFIG) --cflags libsodium)
SODIUM_LIBS := $(shell $(PKG_CONFIG) --libs libsodium)
INCLUDES := -I. -I$(NETWORK_DIR) -I$(ARE_DIR) -I$(ARE_DIR)/ot -I$(MCL_DIR)/include -I$(EMP_DIR)/include
FLAGS := -std=c++17 -fopenmp -march=native -maes -mpclmul -mssse3 -DARE_SHUFFLER_PREFLIGHT -MMD -MP
EMP_LIBS := -L$(EMP_DIR)/lib -lemp-tool -Wl,-rpath,$(abspath $(EMP_DIR)/lib) -lcrypto -lpthread

.PHONY: all clean
all: $(TARGETS)

$(BIN_DIR):
	mkdir -p $@

$(BIN_DIR)/client $(BIN_DIR)/evaluator: MCL_LIB := $(MCL_DIR)/lib/libmcl.a
$(BIN_DIR)/client: $(NETWORK_DIR)/client.cpp
$(BIN_DIR)/evaluator: $(NETWORK_DIR)/evaluator.cpp
$(BIN_DIR)/relay: relay.cpp
$(TARGETS): Makefile | $(BIN_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(FLAGS) $(INCLUDES) $(SODIUM_CFLAGS) $(filter %.cpp,$^) -o $@ $(LDFLAGS) $(MCL_LIB) $(EMP_LIBS) $(SODIUM_LIBS) $(LDLIBS)

-include $(TARGETS:%=%.d)

clean:
	$(RM) $(TARGETS) $(TARGETS:%=%.d)
