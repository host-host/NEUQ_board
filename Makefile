CFLAGS = -O2 -Wall
LDFLAGS = -lssl -lcrypto -lcurl -lz
CC = gcc
CXX = g++

SRC_C = $(wildcard code/lib/*.c)
SRC_CPP = $(wildcard code/lib/*.cpp)
OBJS = $(patsubst code/lib/%.c, build/%.o, $(SRC_C)) \
       $(patsubst code/lib/%.cpp, build/%.o, $(SRC_CPP))

SRC_MAIN = $(wildcard code/*.cpp)
MAIN_OBJS = $(patsubst code/%.cpp, build/%.main.o, $(SRC_MAIN))
BINS = $(patsubst code/%.cpp, build/%, $(SRC_MAIN))
DEPS = $(OBJS:.o=.d) $(MAIN_OBJS:.o=.d)

all: $(BINS)

build:
	@mkdir -p build

build/%.o: code/lib/%.c build/%.d | build
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

build/%.o: code/lib/%.cpp build/%.d | build
	$(CXX) $(CFLAGS) -MMD -MP -c $< -o $@

build/%.main.o: code/%.cpp build/%.main.d | build
	$(CXX) $(CFLAGS) -MMD -MP -c $< -o $@

build/%: build/%.main.o $(OBJS) | build
	$(CXX) $^ -o $@ $(CFLAGS) $(LDFLAGS)

$(DEPS): ;
include $(wildcard $(DEPS))

clean:
	rm -rf build

.PRECIOUS: build/%.o build/%.main.o

.PHONY: all clean
