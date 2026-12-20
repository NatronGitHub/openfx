# C++17, which the Support library requires (Apple clang defaults to C++14), unless CXX already
# has a -std option. CXXSTD chooses the standard, as a bare name (`make CXXSTD=c++20`) or as the
# whole flag (`make CXXSTD=-std=c++20`, `--std=c++20`, or MSVC's `/std:c++20`). A -std option
# wins over a CXXSTD from the environment (openfx-arena's CI sets both), but not over one given
# on the command line: if both are on the command line, both flags stay and CXXSTD's, which
# comes last, wins. The same rule as ../Plugins/Makefile.master.
ifneq ($(findstring -std=,$(CXX)),)
  ifneq ($(origin CXXSTD),command line)
    override CXXSTD :=
  endif
endif
CXXSTD ?= c++17
override CXXSTD := $(if $(filter -std=% --std=% /std:%,$(CXXSTD)),$(strip $(CXXSTD)),$(if $(strip $(CXXSTD)),-std=$(strip $(CXXSTD))))
CXXFLAGS = -g -I../../include -I../include $(CXXSTD)

default : libOfxSupport.a

# The objects, then one ar over them all: archive-member rules (libOfxSupport.a(x.o)) run one ar per
# member on the same archive, and parallel make (make -j) then loses members or corrupts the archive
OBJECTS = ofxsMultiThread.o \
	ofxsInteract.o \
	ofxsDrawContextOpenGL.o \
	ofxsProperty.o \
	ofxsLog.o \
	ofxsCore.o \
	ofxsPropertyValidation.o \
	ofxsImageEffect.o \
	ofxsParams.o

libOfxSupport.a : $(OBJECTS)
	rm -f $@
	$(AR) $(ARFLAGS) $@ $(OBJECTS)
	ranlib $@

.PHONY : clean
clean :
	rm -f libOfxSupport.a $(OBJECTS)
