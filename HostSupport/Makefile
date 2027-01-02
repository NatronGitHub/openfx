# Variables to set to help you
#   EXPAT_CFLAGS  - the compiler flags for the expat XML parser headers (default: from pkg-config;
#                   EXPAT_INCLUDE=<dir> is also accepted)
#   DST_DIR       - the directory to put the built library in
#   DEBUG         - whether to build the libraries with debug information, or optimise.
#   OPTIMISE      - optimisation flags override.

OS = $(shell uname)
DEBUG ?= false
ifdef EXPAT_INCLUDE
  EXPAT_CFLAGS ?= -I$(EXPAT_INCLUDE)
else
  EXPAT_CFLAGS ?= $(shell pkg-config --cflags expat 2>/dev/null)
endif
OBJSUF ?= .o
LIBSUF ?= .a
LIBPREFIX ?= lib
LIBNAME ?= ofxHost

LIBTARGET = $(LIBPREFIX)$(LIBNAME)$(LIBSUF)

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

INT_DIR ?= $(DST_DIR)

CXX_OSFLAGS = 
RANLIB = echo

ifeq ($(OS),Darwin) 
  # Universal 32/64 is useful only on OSX 10.4 (i386/ppc), 10.5 (i386/ppc) and 10.6 (i386/x86_64).
  ifeq ($(shell uname -r | sed 's/^\(.*\)\..*\..*/\1/'), 10)
    # OSX 10.6 (Snow Leopard), build for i386/x86_64
    MACOSX := 10.6
    MACOSXSDK := 10.6
    CXX_OSFLAGS=-arch i386 -arch x86_64 -DBYTEORDER=1234
  endif
  ifeq ($(shell uname -r | sed 's/^\(.*\)\..*\..*/\1/'), 8)
    # OSX 10.4 (Tiger)
    MACOSX := 10.4
    MACOSXSDK := 10.4u
    CXX_OSFLAGS=-arch i386 -arch ppc
  endif
  ifeq ($(shell uname -r | sed 's/^\(.*\)\..*\..*/\1/'), 9)
    # OSX 10.5 (Leopard)
    MACOSX := 10.5
    MACOSXSDK := 10.5
    CXX_OSFLAGS=-arch i386 -arch ppc
  endif
  RANLIB = ranlib
endif

HEADERS = include/ofxhBinary.h                  \
	include/ofxhArchDirs.h               \
   include/ofxhClip.h                           \
   include/ofxhDrawSuiteOpenGL.h                \
   include/ofxhGPUImage.h                       \
   include/ofxhHost.h                           \
   include/ofxhImageEffect.h                    \
   include/ofxhImageEffectAPI.h                 \
   include/ofxhInteract.h                       \
   include/ofxhMemory.h                         \
   include/ofxhParam.h                          \
   include/ofxhPluginAPICache.h                 \
   include/ofxhPluginCache.h                    \
   include/ofxhProgress.h                       \
   include/ofxhPropertySuite.h                  \
   include/ofxhTimeLine.h                       \
   include/ofxhUtilities.h                      \
   include/ofxhXml.h                            \
   ../include/ofxCore.h                         \
  ../include/ofxImageEffect.h                   \
  ../include/ofxInteract.h                      \
  ../include/ofxKeySyms.h                       \
  ../include/ofxMemory.h                        \
  ../include/ofxMessage.h                       \
  ../include/ofxMultiThread.h                   \
  ../include/ofxParam.h                         \
  ../include/ofxProgress.h                      \
  ../include/ofxProperty.h                      \
  ../include/ofxTimeLine.h


INCLUDES += -I../include -Iinclude $(EXPAT_CFLAGS)

# C++17, which HostSupport requires (Apple clang defaults to C++14), unless
# CXX or OPTIMISE already has a -std option. CXXSTD chooses the standard, as a bare name
# (`make CXXSTD=c++20`) or as the whole flag (`make CXXSTD=-std=c++20`, `--std=c++20`, or MSVC's
# `/std:c++20`). A -std option wins over a CXXSTD from the environment (openfx-arena's CI sets
# both), but not over one given on the command line: if both are on the command line, both flags
# stay and CXXSTD's, which comes last, wins. The same rule as ../Support/Plugins/Makefile.master.
ifneq ($(findstring -std=,$(CXX) $(OPTIMISE)),)
  ifneq ($(origin CXXSTD),command line)
    override CXXSTD :=
  endif
endif
CXXSTD ?= c++17
override CXXSTD := $(if $(filter -std=% --std=% /std:%,$(CXXSTD)),$(strip $(CXXSTD)),$(if $(strip $(CXXSTD)),-std=$(strip $(CXXSTD))))

CXXFLAGS = $(CXX_OSFLAGS) $(INCLUDES) $(OPTIMISE) $(CXXSTD)

objects = $(INT_DIR)/ofxhParam$(OBJSUF) \
	$(INT_DIR)/ofxhImageEffectAPI$(OBJSUF) \
	$(INT_DIR)/ofxhUtilities$(OBJSUF) \
	$(INT_DIR)/ofxhHost$(OBJSUF) \
	$(INT_DIR)/ofxhInteract$(OBJSUF) \
	$(INT_DIR)/ofxhBinary$(OBJSUF) \
	$(INT_DIR)/ofxhClip$(OBJSUF) \
	$(INT_DIR)/ofxhImageEffect$(OBJSUF) \
	$(INT_DIR)/ofxhMemory$(OBJSUF) \
	$(INT_DIR)/ofxhPluginAPICache$(OBJSUF) \
	$(INT_DIR)/ofxhPluginCache$(OBJSUF) \
	$(INT_DIR)/ofxhPropertySuite$(OBJSUF)

$(DST_DIR)/$(LIBTARGET): $(objects)
	rm -f $(DST_DIR)/$(LIBTARGET)
	ar -rc $(DST_DIR)/$(LIBTARGET) $(objects)
	$(RANLIB) $(DST_DIR)/$(LIBTARGET)

$(objects) : $(DST_DIR)/%.o : src/%.cpp
	mkdir -p $(INT_DIR)
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(objects) : $(HEADERS)

all : $(DST_DIR)/$(LIBTARGET)

clean :
	rm -f $(DST_DIR)/$(LIBTARGET)
	rm -f $(INT_DIR)/*$(OBJSUF)


