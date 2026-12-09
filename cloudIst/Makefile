CC = gcc

CFLAGS = -ggdb -std=c17 -D_POSIX_C_SOURCE=200809L -pthread \
		 -Wall -Werror -Wextra \
		 -Wcast-align -Wconversion -Wfloat-equal -Wformat=2 -Wnull-dereference -Wshadow -Wsign-conversion -Wundef -Wunreachable-code -Wunused \
		 -fsanitize=undefined

ifneq ($(shell uname -s),Darwin) # if not MacOS
	CFLAGS += -fmax-errors=5
endif

.PHONY: all clean format

OBJS = datacenter.o datacenter_utils.o resources.o buffer.o session.o host.o \
       parser.o filesystem.o

all: cloudIST

cloudIST: main.c $(OBJS)
	$(CC) $(CFLAGS) -o cloudIST main.c $(OBJS) -lm

%.o: %.c %.h ../common/common.h ../common/constants.h ../common/protocol.h
	$(CC) $(CFLAGS) -c $<

%.o: ../common/%.c ../common/%.h ../common/common.h ../common/constants.h
	$(CC) $(CFLAGS) -c $<

clean:
	rm -f *.o cloudIST

format:
	@which clang-format >/dev/null 2>&1 || echo "Please install clang-format to run this command"
	clang-format -i *.c *.h