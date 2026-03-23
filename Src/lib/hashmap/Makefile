CC      = gcc
CFLAGS  = -std=c11 -Wall -Wextra -Wpedantic -g
TARGET  = ../tests/test_hashmap
SRCS    = hashmap.c ../tests/test_hashmap.c

.PHONY: all run clean

all: $(TARGET)

$(TARGET): $(SRCS) hashmap.h
	$(CC) $(CFLAGS) -I. -o $(TARGET) $(SRCS)

run: all
	$(TARGET)

clean:
	$(RM) $(TARGET) $(TARGET).exe
