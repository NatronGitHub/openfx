DEBUG ?= false
# expat (the system one): compiler and linker flags from pkg-config, or EXPAT_INCLUDE=<dir> and
# EXPAT_LIBS="-L<dir> -lexpat"
ifdef EXPAT_INCLUDE
  EXPAT_CFLAGS ?= -I$(EXPAT_INCLUDE)
else
  EXPAT_CFLAGS ?= $(shell pkg-config --cflags expat 2>/dev/null)
endif
ifdef EXPAT_INCLUDE
  # headers from EXPAT_INCLUDE: don't take the library from another expat (pkg-config)
  EXPAT_LIBS ?= -lexpat
else
  EXPAT_LIBS ?= $(shell pkg-config --libs expat 2>/dev/null || echo -lexpat)
endif
OBJSUF ?= .o
LIBSUF ?= .a
LIBPREFIX ?= lib
LIBNAME ?= ofxHost
OS = $(shell uname)
DEBUG ?= false
OFXSLIB = $(LIBPREFIX)$(LIBNAME)$(LIBSUF)

ifeq ($(DEBUG), true)
  DST_DIR = $(OS)-debug
  OPTIMISE ?= -g -Wall
else ifeq ($(DEBUG), instrument)
  DST_DIR = $(OS)-instrument
  OPTIMISE ?= -g -O3 -Wall
else
  DST_DIR = $(OS)-release
  OPTIMISE ?= -O2 -Wall
endif

# C++17, which Support and HostSupport require (Apple clang defaults to C++14), unless
# CXX or OPTIMISE already has a -std option. CXXSTD chooses the standard, as a bare name
# (`make CXXSTD=c++20`) or as the whole flag (`make CXXSTD=-std=c++20`, `--std=c++20`, or MSVC's
# `/std:c++20`). A -std option wins over a CXXSTD from the environment (openfx-arena's CI sets
# both), but not over one given on the command line: if both are on the command line, both flags
# stay and CXXSTD's, which comes last, wins. The same rule as ../../Support/Plugins/Makefile.master.
ifneq ($(findstring -std=,$(CXX) $(OPTIMISE)),)
  ifneq ($(origin CXXSTD),command line)
    override CXXSTD :=
  endif
endif
CXXSTD ?= c++17
override CXXSTD := $(if $(filter -std=% --std=% /std:%,$(CXXSTD)),$(strip $(CXXSTD)),$(if $(strip $(CXXSTD)),-std=$(strip $(CXXSTD))))

# HostSupport's multi-thread suite uses pthread_create (std::thread only for the thread ids;
# -pthread: needed with glibc < 2.34)
THREAD_LIBS ?= -pthread

INCFLAGS = -I../include -I../../include $(EXPAT_CFLAGS)
CXXFLAGS = $(INCFLAGS) $(OPTIMISE) $(CXXSTD)

HOST_DEMO_FILES = $(DST_DIR)/hostDemo.o \
	$(DST_DIR)/hostDemoClipInstance.o     \
	$(DST_DIR)/hostDemoEffectInstance.o   \
	$(DST_DIR)/hostDemoHostDescriptor.o   \
	$(DST_DIR)/hostDemoParamInstance.o    

all : $(DST_DIR)/hostDemo $(DST_DIR)/cacheDemo $(DST_DIR)/propsetDump $(DST_DIR)/suiteHandleChecks

clean :
	rm -f $(DST_DIR)/*.o $(DST_DIR)/cacheDemo $(DST_DIR)/hostDemo $(DST_DIR)/propsetDump $(DST_DIR)/suiteHandleChecks
	cd ..; make clean DEBUG=$(DEBUG) EXPAT_CFLAGS="$(EXPAT_CFLAGS)" OBJSUF=$(OBJSUF) LIBSUF=$(LIBSUF) \
	LIBPREFIX=$(LIBPREFIX) LIBNAME=$(LIBNAME); 

$(OFXSLIB):
	cd ..; make DEBUG=$(DEBUG) EXPAT_CFLAGS="$(EXPAT_CFLAGS)" OBJSUF=$(OBJSUF) LIBSUF=$(LIBSUF) \
	LIBPREFIX=$(LIBPREFIX) LIBNAME=$(LIBNAME); 


# the objects depend on the hostDemo headers (MyEffectInstance and MyClipInstance are shared)
HOST_DEMO_HEADERS = $(wildcard hostDemo*.h)

$(HOST_DEMO_FILES) : $(DST_DIR)/%.o : %.cpp $(HOST_DEMO_HEADERS)
	mkdir -p $(DST_DIR)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(DST_DIR)/cacheDemo : cacheDemo.cpp $(OFXSLIB)
	mkdir -p $(DST_DIR)
	$(CXX) $(CXXFLAGS) cacheDemo.cpp -o $(DST_DIR)/cacheDemo -L../$(DST_DIR) -lofxHost $(EXPAT_LIBS) -ldl $(THREAD_LIBS)

$(DST_DIR)/hostDemo : $(HOST_DEMO_FILES)  $(OFXSLIB)
	mkdir -p $(DST_DIR)
	$(CXX) $(CXXFLAGS) $(HOST_DEMO_FILES) -o $(DST_DIR)/hostDemo -L../$(DST_DIR) -lofxHost $(EXPAT_LIBS) -ldl $(THREAD_LIBS)

# propsetDump: dump the property sets HostSupport creates (used by scripts/audit-propsets.py)
PROPSET_DUMP_FILES = $(DST_DIR)/propsetDump.o \
	$(DST_DIR)/hostDemoClipInstance.o     \
	$(DST_DIR)/hostDemoEffectInstance.o   \
	$(DST_DIR)/hostDemoHostDescriptor.o   \
	$(DST_DIR)/hostDemoParamInstance.o

$(DST_DIR)/propsetDump.o : propsetDump.cpp $(HOST_DEMO_HEADERS)
	mkdir -p $(DST_DIR)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(DST_DIR)/propsetDump : $(PROPSET_DUMP_FILES) $(OFXSLIB)
	mkdir -p $(DST_DIR)
	$(CXX) $(CXXFLAGS) $(PROPSET_DUMP_FILES) -o $(DST_DIR)/propsetDump -L../$(DST_DIR) -lofxHost $(EXPAT_LIBS) -ldl $(THREAD_LIBS)

# suiteHandleChecks: the unit checks of HostSupport (run by .github/scripts/hostdemo-checks.sh),
# from HostSupport/tests: the functional checks of functional/, and the regression checks of
# regression/, on these host classes (built here, next to hostDemo, as the CMake build has them
# in HostSupport/tests)
TESTS_DIR = ../tests
SUITE_HANDLE_CHECKS_FILES = $(DST_DIR)/suiteHandleChecks.o \
	$(DST_DIR)/suiteHandleRegressions.o \
	$(DST_DIR)/hostDemoClipInstance.o     \
	$(DST_DIR)/hostDemoEffectInstance.o   \
	$(DST_DIR)/hostDemoHostDescriptor.o   \
	$(DST_DIR)/hostDemoParamInstance.o

$(DST_DIR)/suiteHandleChecks.o : $(TESTS_DIR)/functional/suiteHandleChecks.cpp $(TESTS_DIR)/suiteHandleChecks.h $(HOST_DEMO_HEADERS)
	mkdir -p $(DST_DIR)
	$(CXX) $(CXXFLAGS) -I$(TESTS_DIR) -I. -c -o $@ $<

$(DST_DIR)/suiteHandleRegressions.o : $(TESTS_DIR)/regression/suiteHandleRegressions.cpp $(TESTS_DIR)/suiteHandleChecks.h $(HOST_DEMO_HEADERS)
	mkdir -p $(DST_DIR)
	$(CXX) $(CXXFLAGS) -I$(TESTS_DIR) -I. -c -o $@ $<

$(DST_DIR)/suiteHandleChecks : $(SUITE_HANDLE_CHECKS_FILES) $(OFXSLIB)
	mkdir -p $(DST_DIR)
	$(CXX) $(CXXFLAGS) $(SUITE_HANDLE_CHECKS_FILES) -o $(DST_DIR)/suiteHandleChecks -L../$(DST_DIR) -lofxHost $(EXPAT_LIBS) -ldl $(THREAD_LIBS)
