CC      = gcc
CFLAGS  = -std=gnu11 -Wall -Wextra -Wpedantic -g
TARGET  = ../tests/test_array
SRCS    = array.c ../tests/test_array.c

.PHONY: all run clean

all: $(TARGET)

$(TARGET): $(SRCS) array.h
	$(CC) $(CFLAGS) -I. -o $@ $(SRCS)

run: all
	$(TARGET)

clean:
	$(RM) $(TARGET) $(TARGET).exe
