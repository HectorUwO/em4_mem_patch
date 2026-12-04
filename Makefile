# EM4 Memory Patcher - build with MinGW-w64 (mingw32-make on Windows, make in MSYS2/Linux).
#
#   make            build/em4p.exe (console) and build/em4p-gui.exe (Dear ImGui)
#   make clean
#
# Two compilers are needed: a 64-bit one for the tool and a 32-bit (i686) one
# for build/dinput8.dll, which runs inside the 32-bit game. Set CC32 if your
# i686 gcc is elsewhere.
#
# ld may warn ".rsrc merge failure: multiple non-default manifests": MinGW links
# its own default-manifest.o as well. Ours (res/em4p.manifest) is the one kept.

ifeq ($(origin CC),default)
CC := gcc
endif
ifeq ($(origin CXX),default)
CXX := g++
endif
CC32    ?= D:/dev/tools/mingw32/bin/gcc.exe
WINDRES ?= windres

WARN     := -Wall -Wextra -Wpedantic -Wshadow
CFLAGS   ?= -O2
CFLAGS   += -std=c11 $(WARN) -Wconversion -Wno-sign-conversion
CXXFLAGS ?= -O2
CXXFLAGS += -std=c++17 -Ithird_party/imgui -DIMGUI_DISABLE_DEMO_WINDOWS
LDFLAGS  += -static -s

BUILD  := build
CORE   := pe em4build fileio patcher borderless movies win
IMGUI  := imgui imgui_draw imgui_tables imgui_widgets imgui_demo imgui_impl_win32 imgui_impl_dx11

CORE_O  := $(CORE:%=$(BUILD)/%.o)
IMGUI_O := $(IMGUI:%=$(BUILD)/imgui/%.o)
RES_O   := $(BUILD)/em4p.res.o
DLL     := $(BUILD)/dinput8.dll
HDRS    := $(wildcard src/*.h) res/resource.h

all: $(BUILD)/em4p.exe $(BUILD)/em4p-gui.exe

$(BUILD) $(BUILD)/imgui:
	mkdir -p $@

$(DLL): src/borderless/dinput8.c src/borderless/dinput8.def src/borderless/lighting.c src/borderless/perf.c | $(BUILD)
	$(CC32) -std=c11 -O2 -Wall -Wextra -shared -s -static-libgcc -Wl,--kill-at,--enable-stdcall-fixup -o $@ $(filter-out %lighting.c %perf.c,$^)

$(BUILD)/%.o: src/%.c $(HDRS) | $(BUILD)
	$(CC) $(CFLAGS) -c -o $@ $<

$(BUILD)/imgui/%.o: third_party/imgui/%.cpp | $(BUILD)/imgui
	$(CXX) $(CXXFLAGS) -c -o $@ $<

$(BUILD)/gui.o: src/gui.cpp $(HDRS) | $(BUILD)
	$(CXX) $(CXXFLAGS) $(WARN) -c -o $@ $<

$(RES_O): res/em4p.rc res/em4p.manifest res/resource.h $(DLL) em4s.st
	$(WINDRES) -I res -I $(BUILD) -I . -O coff -o $@ res/em4p.rc

$(BUILD)/em4p.exe: $(CORE_O) $(BUILD)/cli.o $(RES_O)
	$(CC) -municode -o $@ $^ $(LDFLAGS)

$(BUILD)/em4p-gui.exe: $(CORE_O) $(BUILD)/gui.o $(IMGUI_O) $(RES_O)
	$(CXX) -municode -mwindows -o $@ $^ $(LDFLAGS) -ld3d11 -ld3dcompiler -ldwmapi -lgdi32 -lcomdlg32 -lshell32 -ladvapi32

clean:
	rm -rf $(BUILD)

.PHONY: all clean
