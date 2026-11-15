UNAME_S = $(shell uname -s)

OBJ = main.o cpu.o ops.o fpu.o disasm.o q800.o via.o escc.o esp.o scsi.o

ifeq ($(UNAME_S),Darwin)
	CXX = clang++ -I/opt/local/include
	LIBS = -L/opt/local/lib -lcapstone
else
	CXX = clang++
	LIBS = -lcapstone
endif

OPT = -O2 -g
CXXFLAGS = -std=c++17 -Wall -Wextra $(OPT)
DEP = $(OBJ:.o=.d)
EXE = q800sim

.PHONY: all clean

all: $(EXE)

$(EXE): $(OBJ)
	$(CXX) $(CXXFLAGS) $(OBJ) $(LIBS) -o $(EXE)

%.o: %.cc
	$(CXX) -MMD $(CXXFLAGS) -c $<

-include $(DEP)

clean:
	rm -f $(EXE) $(OBJ) $(DEP)
