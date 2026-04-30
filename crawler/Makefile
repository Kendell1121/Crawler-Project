CC      ?= gcc
CFLAGS  ?= -O2 -g -Wall -Wextra -Wno-unused-parameter -pthread -D_GNU_SOURCE
LDFLAGS ?=
LDLIBS  ?= -lpthread

CURL_LIBS ?= -lcurl

SRC := src
BIN := bin
OBJ := build

COMMON_SRCS := $(SRC)/bqueue.c $(SRC)/visited.c $(SRC)/url.c $(SRC)/parse.c \
               $(SRC)/log.c $(SRC)/ipc.c
COMMON_OBJS := $(patsubst $(SRC)/%.c,$(OBJ)/%.o,$(COMMON_SRCS))

CRAWLER_SRC := $(SRC)/crawler_main.c
INDEXER_SRC := $(SRC)/indexer_main.c
QUERY_SRC   := $(SRC)/query_main.c

.PHONY: all clean run dirs

all: dirs $(BIN)/crawler $(BIN)/indexer $(BIN)/query

dirs:
	@mkdir -p $(BIN) $(OBJ)

$(OBJ)/%.o: $(SRC)/%.c
	@mkdir -p $(OBJ)
	$(CC) $(CFLAGS) -c $< -o $@

$(BIN)/crawler: $(COMMON_OBJS) $(OBJ)/crawler_main.o
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS) $(CURL_LIBS) $(LDLIBS)

$(BIN)/indexer: $(COMMON_OBJS) $(OBJ)/indexer_main.o
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS) $(LDLIBS)

$(BIN)/query: $(COMMON_OBJS) $(OBJ)/query_main.o
	@mkdir -p $(BIN)
	$(CC) $(CFLAGS) -o $@ $^ $(LDFLAGS) $(LDLIBS)

clean:
	rm -rf $(BIN) $(OBJ)

# Convenience demo target. Override SEED, DEPTH, PAGES, THREADS, OUT, IPC.
SEED    ?= https://example.com
DEPTH   ?= 2
PAGES   ?= 50
THREADS ?= 8
OUT     ?= data
IPC     ?= /tmp/crawl.sock

run: all
	@mkdir -p $(OUT) $(OUT)/index $(OUT)/pages
	@rm -f $(IPC)
	@echo ">>> starting indexer in background"
	@$(BIN)/indexer --ipc $(IPC) --out $(OUT)/index & \
	  IPID=$$!; \
	  sleep 1; \
	  echo ">>> starting crawler"; \
	  $(BIN)/crawler --seed $(SEED) --max-depth $(DEPTH) --max-pages $(PAGES) \
	                 -t $(THREADS) --out $(OUT) --ipc $(IPC); \
	  echo ">>> crawler done, signaling indexer to flush"; \
	  sleep 1; \
	  kill -INT $$IPID 2>/dev/null; \
	  wait $$IPID 2>/dev/null; \
	  echo ">>> done. try: $(BIN)/query --index $(OUT)/index <terms>"
