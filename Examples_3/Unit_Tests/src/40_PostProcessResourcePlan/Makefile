CXX ?= g++

CPPFLAGS ?= -I../../../../Common_3/Graphics/PostProcess
CXXFLAGS ?= -std=c++17 -O2 -Wall -Wextra -Wpedantic -Wshadow

TARGET := PostProcessResourcePlanCheck
SOURCES := PostProcessResourcePlanCheck.cpp ../../../../Common_3/Graphics/PostProcess/PostProcessResourcePlan.cpp
HEADER := ../../../../Common_3/Graphics/PostProcess/PostProcessResourcePlan.h

.PHONY: all test perf clean

all: $(TARGET)

$(TARGET): $(SOURCES) $(HEADER)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(SOURCES) -o $@

test: $(TARGET)
	./$(TARGET) --test-only

perf: $(TARGET)
	./$(TARGET) --require-perf

clean:
	rm -f $(TARGET)
