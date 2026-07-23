CC = g++
CFLAGS = -Wall -O2 -std=c++17 -pthread
TARGET = dps150_fe

MIDASSYS ?= $(error MIDASSYS not set. Export it, e.g. `export MIDASSYS=/path/to/midas`)
CFLAGS += -I$(MIDASSYS)/include -I$(MIDASSYS)/mxml -I$(MIDASSYS)/mjson -D_DEFAULT_SOURCE -D_XOPEN_SOURCE=600

SRCS = dps150_fe.cxx
OBJS = $(SRCS:.cxx=.o)

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $(TARGET) $(OBJS) \
		-L$(MIDASSYS)/lib -lmidas $(MIDASSYS)/lib/libmidas.a \
		-lrt -pthread -lm -ldl -rdynamic $(MIDASSYS)/lib/mfe.o

%.o: %.cxx
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJS) $(TARGET)

.PHONY: all clean
