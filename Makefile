# Master Makefile for Network File System
CC = gcc
CFLAGS = -I./include -Wall -Wextra -g
LDFLAGS = -lpthread

# Directories
BIN_DIR = bin
SRC_DIR = src
OBJ_DIR = obj

# Create directories
$(shell mkdir -p $(BIN_DIR) $(OBJ_DIR))

# Common object files
COMMON_OBJS = $(OBJ_DIR)/logger.o $(OBJ_DIR)/hashmap.o $(OBJ_DIR)/generic_hashmap.o $(OBJ_DIR)/lru_cache.o

# Targets
all: name_server storage_server client

# Common object files
$(OBJ_DIR)/logger.o: $(SRC_DIR)/common/logger.c
	@echo "Compiling logger.c..."
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR)/hashmap.o: $(SRC_DIR)/common/hashmap.c
	@echo "Compiling hashmap.c..."
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR)/generic_hashmap.o: $(SRC_DIR)/common/generic_hashmap.c
	@echo "Compiling generic_hashmap.c..."
	$(CC) $(CFLAGS) -c $< -o $@

$(OBJ_DIR)/lru_cache.o: $(SRC_DIR)/common/lru_cache.c
	@echo "Compiling lru_cache.c..."
	$(CC) $(CFLAGS) -c $< -o $@

# Name Server
name_server: $(COMMON_OBJS)
	@echo "Building Name Server..."
	$(CC) $(CFLAGS) -D_POSIX_C_SOURCE=200112L $(LDFLAGS) -o $(BIN_DIR)/name_server \
		$(SRC_DIR)/name_server/main.c \
		$(COMMON_OBJS)

# Storage Server
storage_server: $(OBJ_DIR)/logger.o
	@echo "Building Storage Server..."
	$(CC) $(CFLAGS) -D_POSIX_C_SOURCE=200112L -pthread -o $(BIN_DIR)/storage_server \
		$(SRC_DIR)/storage_server/main.c \
		$(OBJ_DIR)/logger.o

# Client
client:
	@echo "Building Client..."
	$(CC) $(CFLAGS) -D_POSIX_C_SOURCE=200112L -o $(BIN_DIR)/client \
		$(SRC_DIR)/client/main.c

# Clean
clean:
	@echo "Cleaning build files..."
	rm -rf $(BIN_DIR)/* $(OBJ_DIR)/*

# Run targets
run-ns:
	@echo "Starting Name Server..."
	./$(BIN_DIR)/name_server

run-ss:
	@echo "Starting Storage Server..."
	./$(BIN_DIR)/storage_server

run-client:
	@echo "Starting Client..."
	./$(BIN_DIR)/client

# Help
help:
	@echo "Available targets:"
	@echo "  make all          - Build all components"
	@echo "  make name_server  - Build Name Server"
	@echo "  make storage_server - Build Storage Server"
	@echo "  make client       - Build Client"
	@echo "  make clean        - Remove build files"
	@echo "  make run-ns       - Run Name Server"
	@echo "  make run-ss       - Run Storage Server"
	@echo "  make run-client   - Run Client"

test: all
	@echo "Building and running tests..."
	$(CC) $(CFLAGS) -o $(BIN_DIR)/test_setup tests/test_setup.c
	$(CC) $(CFLAGS) -o $(BIN_DIR)/test_write_concurrency tests/test_write_concurrency.c
	# Deterministic shell tests are scripts; ensure they are executable
	@chmod +x scripts/tests/*.sh || true
	@echo "Note: Integration tests expect Name Server and Storage Server(s) to be running"
	@./bin/test_setup || true
	@./bin/test_write_concurrency || true

.PHONY: integration rotate-logs
integration: all
	@echo "Starting integration harness... (requires net tools)"
	@scripts/run_integration.sh || true

rotate-logs:
	@bash scripts/rotate_logs.sh || powershell -File scripts/rotate_logs.ps1
	@echo "\nNOTE: The integration test requires Name Server and Storage Server(s) to be running."
	@echo "Run './bin/name_server' and './bin/storage_server 8000 1' before running the concurrency test."
	@echo "Running unit test: test_setup"
	./$(BIN_DIR)/test_setup
	@echo "Running integration test: test_write_concurrency (may fail if servers are not running)"
	./$(BIN_DIR)/test_write_concurrency || true

.PHONY: all clean name_server storage_server client run-ns run-ss run-client help