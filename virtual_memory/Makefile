CXX      = g++
OFLAGS   = -O3
CXXFLAGS = -MMD -MP -std=c++20 -Wall -pedantic -Wunused-parameter -I. $(OFLAGS) -fPIC
SRCS    = VirtMem.cpp Tlb.cpp
OBJS    = $(SRCS:.cpp=.o)
DEPS    = $(OBJS:.o=.d)
TARGET  = libvirtual_memory.a

.PHONY: all clean
all: $(TARGET)
$(TARGET): $(OBJS)
	$(AR) rcs $(TARGET) $(OBJS)
%.o: %.cpp
	$(CXX) $(CXXFLAGS) -c $< -o $@
clean:
	rm -f $(OBJS) $(DEPS) $(TARGET)

.PHONY: clean

-include $(DEPS)
