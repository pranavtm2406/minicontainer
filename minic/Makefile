CC = gcc
CFLAGS = -Wall -Wextra -static
TARGET = minic

SRC = src/main.c src/container.c src/cgroups.c
OBJ = $(SRC:.c=.o)

all: $(TARGET)

$(TARGET): $(OBJ)
	$(CC) $(CFLAGS) -o $@ $^

clean:
	rm -f $(OBJ) $(TARGET)
