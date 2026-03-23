CC      = gcc
CFLAGS  = -std=c11 -Wall -Wextra -Wpedantic -g
TARGET  = ../tests/test_list
SRCS    = list.c ../tests/test_list.c

.PHONY: all run clean

all: $(TARGET)

$(TARGET): $(SRCS) list.h
	$(CC) $(CFLAGS) -I. -o $(TARGET) $(SRCS)

run: all
	$(TARGET)

clean:
	$(RM) $(TARGET) $(TARGET).exe
