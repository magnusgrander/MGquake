# mgquake -- OpenGL 4.5 core only.
#
# There is nothing to switch on the command line: the GL renderer is the only
# renderer in the tree, the model format is the GL one, and every GL entry point
# is resolved at runtime by glad (base/glad.cpp).  So no -DGLQUAKE and no
# -DGL_GLEXT_PROTOTYPES; plain "make" is the whole build.
#
#   make            release build
#   make DEBUG=1    -O0 -g with the address/UB sanitizers
#   make clean

CXX      ?= g++
CXXFLAGS ?= -std=c++17 -g -O2 -fno-strict-aliasing
WARN      = -Wall -Wno-write-strings -Wno-unused-variable -Wno-sign-compare \
            -Wno-stringop-truncation -Wno-format-truncation

SDL_CFLAGS := $(shell sdl2-config --cflags 2>/dev/null)
SDL_LIBS   := $(shell sdl2-config --libs 2>/dev/null)
ifeq ($(SDL_LIBS),)
SDL_CFLAGS := -I/usr/include/SDL2
SDL_LIBS   := -lSDL2
endif

CXXFLAGS += -Iinclude -Ibase -Isrc $(SDL_CFLAGS) -MMD -MP
LDLIBS   := $(SDL_LIBS) -lGL -ldl -lpthread

ifeq ($(DEBUG),1)
CXXFLAGS += -O0 -g -fsanitize=address,undefined
LDLIBS   += -fsanitize=address,undefined
endif

SRCS := $(wildcard src/*.cpp) $(wildcard base/*.cpp)
OBJS := $(SRCS:.cpp=.o)
DEPS := $(OBJS:.o=.d)
BIN  := bin/mgquake

all: $(BIN)

$(BIN): $(OBJS)
	@mkdir -p $(dir $@)
	$(CXX) -o $@ $(OBJS) $(LDLIBS)

%.o: %.cpp
	$(CXX) $(CXXFLAGS) $(WARN) -c $< -o $@

clean:
	rm -f $(OBJS) $(DEPS) $(BIN)

.PHONY: all clean
-include $(DEPS)
