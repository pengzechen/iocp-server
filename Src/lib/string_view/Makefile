CC      = gcc
CFLAGS  = -std=c11 -Wall -Wextra -Wpedantic -g
TARGET  = ../tests/test_string_view
SRCS    = string_view.c ../tests/test_string_view.c

.PHONY: all run clean

all: $(TARGET)

$(TARGET): $(SRCS) string_view.h
	$(CC) $(CFLAGS) -I. -o $(TARGET) $(SRCS)

run: all
	$(TARGET)

clean:
	$(RM) $(TARGET) $(TARGET).exe
