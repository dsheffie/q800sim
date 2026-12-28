UNAME_S = $(shell uname -s)

OBJ = main.o cpu.o ops.o fpu.o disasm.o q800.o dafb.o asc.o mode_page.o via.o escc.o esp.o scsi.o sonic.o net.o uisa_mode.o

# the uisa engine (--engine uisa): built from a uisa checkout whose generated
# tables exist (run `make` there first); without one, --engine uisa is refused
UISA ?= ../uisa
ifneq ($(wildcard $(UISA)/build/uisa_flows.inc),)
	UISA_OBJ = uisa_machine.o uisa_engine.o
	OBJ += $(UISA_OBJ)
	UISA_FLAGS = -DHAVE_UISA -I$(UISA)/model -I$(UISA)/build
endif

ifeq ($(UNAME_S),Darwin)
	CXX = clang++ -I/opt/local/include -I/opt/local/include/slirp -I/opt/local/include/glib-2.0 -I/opt/local/lib/glib-2.0/include
	LIBS = -L/opt/local/lib -lcapstone -lslirp -lglib-2.0 -lintl
else
	CXX = clang++ $(shell pkg-config --cflags slirp)
	LIBS = -lcapstone $(shell pkg-config --libs slirp)
endif

OPT = -O2 -g
# Berkeley SoftFloat-3 (the softfloat submodule): the FPU's arithmetic
SF_BUILD = softfloat/build/Linux-x86_64-GCC
SF_LIB = $(SF_BUILD)/softfloat.a
SF_FLAGS = -Isoftfloat/source/include -DSOFTFLOAT_FAST_INT64 -DLITTLEENDIAN=1
CXXFLAGS = -std=c++17 -Wall -Wextra $(OPT) $(UISA_FLAGS) $(SF_FLAGS)
DEP = $(OBJ:.o=.d)
EXE = q800sim

.PHONY: all clean

all: $(EXE)

$(EXE): $(OBJ) $(SF_LIB)
	$(CXX) $(CXXFLAGS) $(OBJ) $(SF_LIB) $(LIBS) -o $(EXE)

$(SF_LIB):
	$(MAKE) -C $(SF_BUILD)

%.o: %.cc
	$(CXX) -MMD $(CXXFLAGS) -c $<

# uisa's generated code: no -Wextra
uisa_%.o: $(UISA)/model/uisa_%.cc
	$(CXX) -MMD -std=c++17 $(OPT) $(UISA_FLAGS) -w -c $< -o $@

-include $(DEP)

clean:
	rm -f $(EXE) $(OBJ) $(DEP)
