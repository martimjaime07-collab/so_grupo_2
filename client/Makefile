CC = gcc

CFLAGS = -ggdb -std=c2x -D_POSIX_C_SOURCE=200809L -pthread \
		 -Wall -Werror -Wextra \
		 -Wcast-align -Wconversion -Wfloat-equal -Wformat=2 -Wnull-dereference -Wshadow -Wsign-conversion -Wundef -Wunreachable-code -Wunused \
		 -fsanitize=undefined \
		 -I../common

ifneq ($(shell uname -s),Darwin) # if not MacOS
	CFLAGS += -fmax-errors=5
endif

.PHONY: all clean format

TARGETS = client

OBJS = api.o parser.o filesystem.o

all: $(TARGETS)

client: client.c $(OBJS)
	$(CC) $(CFLAGS) -o client client.c $(OBJS)

%.o: %.c %.h ../common/common.h ../common/constants.h ../common/protocol.h
	$(CC) $(CFLAGS) -c $<

%.o: ../common/%.c ../common/%.h ../common/common.h ../common/constants.h
	$(CC) $(CFLAGS) -c $<

clean:
	rm -f *.o $(TARGETS)

format:
	@which clang-format >/dev/null 2>&1 || echo "Please install clang-format to run this command"
	clang-format -i *.c *.h