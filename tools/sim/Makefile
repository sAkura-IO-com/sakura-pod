CXX ?= g++
CXXFLAGS ?= -std=c++17 -O2 -g -fno-exceptions -fno-rtti
ROOT := ../..
INCLUDES := -I$(ROOT)/components/danmaku/include \
            -I$(ROOT)/components/danmaku/src \
            -I stubs
SOURCES := main.cpp \
           $(ROOT)/components/danmaku/src/dm_gfx.cpp \
           $(ROOT)/components/danmaku/src/dm_game.cpp \
           $(ROOT)/components/danmaku/src/dm_ecl.cpp \
           $(ROOT)/components/danmaku/src/dm_anm.cpp \
           $(ROOT)/components/danmaku/src/dm_shots.cpp \
           $(ROOT)/components/danmaku/src/dm_stage1.cpp

dm_sim: $(SOURCES)
	$(CXX) $(CXXFLAGS) $(INCLUDES) -o $@ $(SOURCES)

clean:
	rm -f dm_sim

.PHONY: clean
