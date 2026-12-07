CXX ?= g++

ROOT_DIR := ../../../..
CXXFLAGS ?= -std=c++14 -O2 -Wall -Wextra -Wpedantic -Wshadow -Werror
TARGET := FrameGraphTests
SOURCES := FrameGraphTests.cpp ../FrameGraph.cpp
HEADER := ../../Interfaces/IFrameGraph.h

.PHONY: all test perf clean

all: $(TARGET)

$(TARGET): $(SOURCES) $(HEADER)
	$(CXX) $(CXXFLAGS) $(SOURCES) -o $@

test: $(TARGET)
	./$(TARGET)

perf: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(TARGET)
