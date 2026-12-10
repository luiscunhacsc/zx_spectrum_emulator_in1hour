CC ?= gcc
CFLAGS ?= -O3 -Wall -Wextra -std=c99
SDL_CFLAGS := $(shell sdl2-config --cflags)
SDL_LIBS := $(shell sdl2-config --libs)

TARGET := zxspectrum
SRCS := src/z80.c src/spectrum.c

all: $(TARGET)

$(TARGET): $(SRCS) src/z80.h src/ay8912.h
	$(CC) $(CFLAGS) $(SDL_CFLAGS) $(SRCS) -o $(TARGET) $(SDL_LIBS)

clean:
	rm -f $(TARGET) $(TARGET).exe
