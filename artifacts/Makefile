CXX ?= g++

CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Wpedantic

TARGET := postprocess_resize_test
SOURCES := postprocess_resize_test.cpp

.PHONY: all test clean

all: $(TARGET)

$(TARGET): $(SOURCES)
	$(CXX) $(CXXFLAGS) $(SOURCES) -o $@

test: $(TARGET)
	./$(TARGET)

clean:
	rm -f $(TARGET)
