CC = gcc
CFLAGS = -std=c11 -Wall -O2 $(shell pkg-config --cflags libssh libevent libcurl 2>/dev/null || echo "-I/usr/include")
LDFLAGS = $(shell pkg-config --libs libssh libevent libcurl 2>/dev/null || echo "-lssh -levent -lcurl") -pthread

SRC = src/main.c src/ssh_tunnel.c src/proxy_server.c src/logger.c
OBJ = $(SRC:.c=.o)
TARGET = ssh_http_proxy

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJ)
	$(CC) -o $@ $^ $(LDFLAGS)

%.o: %.c
	$(CC) $(CFLAGS) -Iinclude -c -o $@ $<

clean:
	rm -f $(OBJ) $(TARGET)
