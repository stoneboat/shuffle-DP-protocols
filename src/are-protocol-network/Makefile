BASE_DIR = $(shell cd .. && pwd)

MCL_DIR  = $(BASE_DIR)/utils/mcl/install
EMP_DIR  = $(BASE_DIR)/utils/emp-tool/install
ARE_DIR  = $(BASE_DIR)/are-protocol
SHUFFLER_DIR = $(BASE_DIR)/secure-shuffler
BIN_DIR = bin
PKG_CONFIG ?= pkg-config
SODIUM_PREFIX ?= $(firstword $(wildcard $(BASE_DIR)/utils/libsodium/install $(BASE_DIR)/mpc-baseline/.local/MP-SPDZ-source/local))
ifneq ($(strip $(SODIUM_PREFIX)),)
SODIUM_CFLAGS ?= -I$(SODIUM_PREFIX)/include
SODIUM_LIBS ?= -L$(SODIUM_PREFIX)/lib -Wl,-rpath,$(SODIUM_PREFIX)/lib -lsodium
else
SODIUM_CFLAGS ?= $(shell $(PKG_CONFIG) --cflags libsodium)
SODIUM_LIBS ?= $(shell $(PKG_CONFIG) --libs libsodium)
endif

CXX      = g++
# CHANGED: -I$(EMP_DIR) instead of -I$(EMP_DIR)/include
# REMOVED: SSL_DIR include (not needed on most Linux clusters)
CXXFLAGS = -std=c++17 -O2 -fopenmp \
           -I. -I$(ARE_DIR) -I$(ARE_DIR)/ot \
           -I$(MCL_DIR)/include \
           -I$(EMP_DIR)/include \
           -march=native -maes -mpclmul -mssse3

# Use abspath to ensure the linker finds the absolute path for the rpath
EMP_RPATH = -Wl,-rpath,$(abspath $(EMP_DIR)/lib)

# REMOVED: -L$(SSL_DIR)/lib
EMP_LIBS = -L$(EMP_DIR)/lib -lemp-tool $(EMP_RPATH) -lcrypto -lpthread
LDFLAGS = $(MCL_DIR)/lib/libmcl.a $(EMP_LIBS)

HEADERS = net_serialize.h masked_aggregation.h circuit_stats.h lcb_increments.h lcb_nodes.h distinct_presence.h \
          $(ARE_DIR)/gc_protocol.h \
          $(ARE_DIR)/metrics.h \
          $(ARE_DIR)/ot/rabin_ot_are.h \
          $(ARE_DIR)/ot/string_ot_are.h \
          $(ARE_DIR)/ot/permxor_are.h \
          $(ARE_DIR)/circuits/build_and_chain.h \
          $(ARE_DIR)/circuits/build_bitonic_sort.h \
          $(ARE_DIR)/circuits/build_dp_selection.h \
          $(ARE_DIR)/circuits/build_sequential_sum.h \
          $(ARE_DIR)/circuits/build_tree_sum.h \
          $(ARE_DIR)/circuits/build_tree_mechanism.h \
          $(ARE_DIR)/circuits/build_linear_contextual.h \
          $(ARE_DIR)/circuits/build_distinct_elements.h \
          $(ARE_DIR)/circuits/build_distinct_elements_histogram.h

SHUFFLER_HEADERS = $(SHUFFLER_DIR)/crypto.h $(SHUFFLER_DIR)/shuffler.h
SHARE_KEYS = share_keys.h $(SHUFFLER_HEADERS)
TARGETS = setup evaluator client relay
BIN_TARGETS = $(addprefix $(BIN_DIR)/,$(TARGETS))

all: $(BIN_TARGETS)

$(BIN_DIR):
	mkdir -p $(BIN_DIR)

$(BIN_DIR)/setup: setup.cpp $(ARE_DIR)/noise.h client_noise.h $(HEADERS) $(SHARE_KEYS) | $(BIN_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(SODIUM_CFLAGS) $< -o $@ $(LDFLAGS) $(SODIUM_LIBS)

$(BIN_DIR)/evaluator: evaluator.cpp whole_label.h $(HEADERS) $(SHARE_KEYS) $(SHUFFLER_DIR)/integration/evaluator_receive_shares.h | $(BIN_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(SODIUM_CFLAGS) $< -o $@ $(LDFLAGS) $(SODIUM_LIBS)

$(BIN_DIR)/client: client.cpp whole_label.h $(ARE_DIR)/noise.h client_noise.h $(HEADERS) $(SHARE_KEYS) $(SHUFFLER_DIR)/integration/client_send_shares.h | $(BIN_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(SODIUM_CFLAGS) $< -o $@ $(LDFLAGS) $(SODIUM_LIBS)

$(BIN_DIR)/relay: $(SHUFFLER_DIR)/integration/relay.cpp $(SHUFFLER_HEADERS) | $(BIN_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(SODIUM_CFLAGS) $< -o $@ $(EMP_LIBS) $(SODIUM_LIBS)

$(BIN_DIR)/gen_tables: gen_tables.cpp $(HEADERS) | $(BIN_DIR)
	$(CXX) $(CXXFLAGS) $< -o $@ $(LDFLAGS)

$(BIN_DIR)/test_input_shares: $(ARE_DIR)/test/test_input_shares.cpp whole_label.h $(HEADERS) | $(BIN_DIR)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(SODIUM_CFLAGS) $< -o $@ $(LDFLAGS) $(SODIUM_LIBS)

$(BIN_DIR)/test_distinct: $(ARE_DIR)/test/test_distinct.cpp $(HEADERS) | $(BIN_DIR)
	$(CXX) $(CXXFLAGS) $< -o $@ $(LDFLAGS)

$(BIN_DIR)/test_lcb: $(ARE_DIR)/test/test_lcb.cpp $(HEADERS) | $(BIN_DIR)
	$(CXX) $(CXXFLAGS) $< -o $@ $(LDFLAGS)

$(BIN_DIR)/test_selection: $(ARE_DIR)/test/test_selection.cpp $(HEADERS) | $(BIN_DIR)
	$(CXX) $(CXXFLAGS) $< -o $@ $(LDFLAGS)

$(BIN_DIR)/test_circuit_stats: $(ARE_DIR)/test/test_circuit_stats.cpp $(HEADERS) | $(BIN_DIR)
	$(CXX) $(CXXFLAGS) $< -o $@ $(LDFLAGS)

test: $(BIN_DIR)/test_distinct $(BIN_DIR)/test_lcb $(BIN_DIR)/test_input_shares $(BIN_DIR)/test_selection $(BIN_DIR)/test_circuit_stats
	$(abspath $(BIN_DIR))/test_distinct
	$(abspath $(BIN_DIR))/test_lcb
	$(abspath $(BIN_DIR))/test_input_shares
	$(abspath $(BIN_DIR))/test_selection
	$(abspath $(BIN_DIR))/test_circuit_stats

clean:
	rm -rf $(BIN_DIR)

.PHONY: clean all test
