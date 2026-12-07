CXX ?= g++

COMMON_INCLUDES := -I../../../../Common_3/Graphics/MultiGPU -I../../../../
COMMON_WARNINGS := -Wall -Wextra -Wpedantic -Wshadow -Wno-ignored-qualifiers -Wno-deprecated-copy
CXXFLAGS ?= -std=c++17 -O2 $(COMMON_WARNINGS)
CPPFLAGS ?= $(COMMON_INCLUDES)

TARGET := MultiGpuFrameSyncCheck
SOURCE := MultiGpuFrameSyncCheck.cpp
HEADERS := ../../../../Common_3/Graphics/MultiGPU/MultiGpuFrameSync.h \
           ../../../../Common_3/Graphics/MultiGPU/ForgeMultiGpuFrameSync.h

.PHONY: all test perf table clean

all: $(TARGET)

$(TARGET): $(SOURCE) $(HEADERS)
	$(CXX) $(CPPFLAGS) $(CXXFLAGS) $(SOURCE) -o $@

test: $(TARGET)
	./$(TARGET) --test-only

perf: $(TARGET)
	./$(TARGET) --require-perf

table: $(TARGET)
	./$(TARGET) --print-table > /tmp/multi_gpu_frame_sync_table.csv
	head -n 7 /tmp/multi_gpu_frame_sync_table.csv
	@echo "CSV rows: $$(wc -l < /tmp/multi_gpu_frame_sync_table.csv)"

clean:
	rm -f $(TARGET)
