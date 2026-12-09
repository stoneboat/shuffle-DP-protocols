NETWORK_DIR := ../../are-protocol-network
BIN_DIR ?= $(NETWORK_DIR)/bin
TARGETS := $(addprefix $(abspath $(BIN_DIR))/,setup client evaluator relay)

.PHONY: all clean
all:
	$(MAKE) -C $(NETWORK_DIR) BIN_DIR="$(abspath $(BIN_DIR))" $(TARGETS)

clean:
	$(RM) $(TARGETS)
