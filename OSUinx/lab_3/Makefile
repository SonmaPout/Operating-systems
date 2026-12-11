CXX      ?= c++
CXXFLAGS ?= -O2
CXXFLAGS += -std=c++17 -Wall -Wextra -pedantic

all: dedup

dedup: dedup.cpp
	$(CXX) $(CXXFLAGS) -o $@ $<

clean:
	rm -f dedup

.PHONY: all clean
