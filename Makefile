CC      ?= cc
CFLAGS  ?= -Wall -Wextra -std=c11 -g
CFLAGS  += -pthread -Icommon -MMD -MP
LDFLAGS += -pthread

UNAME_S := $(shell uname -s)
ifeq ($(UNAME_S),Darwin)
    CFLAGS += -D_DARWIN_C_SOURCE
else
    CFLAGS += -D_GNU_SOURCE
endif

COMMON_SRC := $(wildcard common/*.c)
COMMON_OBJ := $(COMMON_SRC:.c=.o)

BINS :=
ifneq ($(wildcard scheduler/*.c),)
BINS += scheduler_bin
endif
ifneq ($(wildcard worker/*.c),)
BINS += worker_bin
endif
ifneq ($(wildcard client/*.c),)
BINS += client_bin
endif

.PHONY: all clean scheduler worker client

all: $(BINS)

scheduler: scheduler_bin
worker: worker_bin
client: client_bin

# Each component builds from its own directory plus common/.
scheduler_bin: $(patsubst %.c,%.o,$(wildcard scheduler/*.c)) $(COMMON_OBJ)
	@mkdir -p bin
	$(CC) $^ -o bin/scheduler $(LDFLAGS)

worker_bin: $(patsubst %.c,%.o,$(wildcard worker/*.c)) $(COMMON_OBJ)
	@mkdir -p bin
	$(CC) $^ -o bin/worker $(LDFLAGS)

client_bin: $(patsubst %.c,%.o,$(wildcard client/*.c)) $(COMMON_OBJ)
	@mkdir -p bin
	$(CC) $^ -o bin/client $(LDFLAGS)

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -rf bin */*.o */*.d

-include $(wildcard */*.d)
