RACK_DIR ?= .
RACK_EDITION := Free
RACK_VERSION_MAJOR := 2
RACK_VERSION ?= $(patsubst v%,%,$(shell git describe --tags --match "v$(RACK_VERSION_MAJOR).*"))

FLAGS += -Iinclude -Idep/include -Ithird_party/angelscript/include -Ithird_party/angelscript/add_on

include arch.mk

# Sources and build flags

SOURCES += dep/nanovg/src/nanovg.c
SOURCES += dep/osdialog/osdialog.c
SOURCES += dep/oui-blendish/blendish.c
SOURCES += dep/pffft/pffft.c dep/pffft/fftpack.c
SOURCES += dep/tinyexpr/tinyexpr.c
ANGELSCRIPT_SOURCES := \
	as_atomic as_builder as_bytecode as_callfunc as_callfunc_arm64 as_callfunc_x64_gcc \
	as_compiler as_configgroup as_context as_datatype as_gc as_generic as_globalproperty \
	as_memory as_module as_objecttype as_outputbuffer as_parser as_restore as_scriptcode \
	as_scriptengine as_scriptfunction as_scriptnode as_scriptobject as_string as_string_util \
	as_thread as_tokenizer as_typeinfo as_variablescope
SOURCES += $(patsubst %,third_party/angelscript/source/%.cpp,$(ANGELSCRIPT_SOURCES))
SOURCES += third_party/angelscript/add_on/scriptstdstring/scriptstdstring.cpp
SOURCES += third_party/angelscript/add_on/scriptstdstring/scriptstdstring_utils.cpp
SOURCES += third_party/angelscript/add_on/scriptarray/scriptarray.cpp
SOURCES += third_party/angelscript/add_on/scriptdictionary/scriptdictionary.cpp
SOURCES += third_party/angelscript/add_on/scriptmath/scriptmath.cpp
SOURCES += third_party/angelscript/add_on/scriptbuilder/scriptbuilder.cpp
ifdef ARCH_MAC
SOURCES += third_party/angelscript/source/as_callfunc_arm64_xcode.S
endif
SOURCES += $(wildcard src/*.c src/*/*.c)
SOURCES += $(wildcard src/*.cpp src/*/*.cpp)

build/src/common.cpp.o: FLAGS += -D_RACK_VERSION=$(RACK_VERSION)
build/dep/tinyexpr/tinyexpr.c.o: FLAGS += -DTE_POW_FROM_RIGHT -DTE_NAT_LOG

FLAGS += -fPIC
LDFLAGS += -shared

ifdef ARCH_LIN
	SED := sed -i
	TARGET := libRack.so

	SOURCES += dep/osdialog/osdialog_zenity.c

	# This prevents static variables in the DSO (dynamic shared object) from being preserved after dlclose().
	# I don't really understand the side effects (see GCC manual), but so far tests are positive.
	FLAGS += -fno-gnu-unique

	LDFLAGS += -Wl,--whole-archive
	LDFLAGS += -static-libstdc++ -static-libgcc
	LDFLAGS += dep/lib/libGLEW.a dep/lib/libglfw3.a dep/lib/libjansson.a dep/lib/libcurl.a dep/lib/libssl.a dep/lib/libcrypto.a dep/lib/libarchive.a dep/lib/libzstd.a dep/lib/libspeexdsp.a dep/lib/libsamplerate.a dep/lib/librtmidi.a dep/lib/librtaudio.a
	LDFLAGS += -Wl,--no-whole-archive
	LDFLAGS += -lpthread -lGL -ldl -lX11 -lasound -ljack -lpulse -lpulse-simple
endif

ifdef ARCH_MAC
	SED := sed -i ''
	TARGET := libRack.dylib

	SOURCES += $(wildcard src/*.m src/*/*.m)
	SOURCES += $(wildcard src/*.mm src/*/*.mm)
	SOURCES += dep/osdialog/osdialog_mac.m
	LDFLAGS += -lpthread -ldl
	LDFLAGS += -framework SystemConfiguration -framework Cocoa -framework OpenGL -framework IOKit -framework CoreVideo -framework CoreAudio -framework CoreMIDI -framework AVFoundation
	LDFLAGS += -Wl,-all_load
	LDFLAGS += dep/lib/libGLEW.a dep/lib/libglfw3.a dep/lib/libjansson.a dep/lib/libcurl.a dep/lib/libssl.a dep/lib/libcrypto.a -Wl,-load_hidden,dep/lib/libarchive.a -Wl,-load_hidden,dep/lib/libzstd.a dep/lib/libspeexdsp.a dep/lib/libsamplerate.a -Wl,-load_hidden,dep/lib/librtmidi.a -Wl,-load_hidden,dep/lib/librtaudio.a
endif

ifdef ARCH_WIN
	SED := sed -i
	TARGET := libRack.dll

	SOURCES += dep/osdialog/osdialog_win.c
	LDFLAGS += -municode
	LDFLAGS += -Wl,--export-all-symbols
	LDFLAGS += -Wl,--out-implib,$(TARGET).a
	LDFLAGS += -Wl,-Bstatic -Wl,--whole-archive
	LDFLAGS += dep/lib/libglew32.a dep/lib/libglfw3.a dep/lib/libjansson.a dep/lib/libspeexdsp.a dep/lib/libsamplerate.a dep/lib/libarchive.a dep/lib/libzstd.a dep/lib/libcurl.a dep/lib/libssl.a dep/lib/libcrypto.a dep/lib/librtaudio.a dep/lib/librtmidi.a
	LDFLAGS += -Wl,-Bdynamic -Wl,--no-whole-archive
	LDFLAGS += -lpthread -lopengl32 -lgdi32 -lws2_32 -lcomdlg32 -lole32 -ldsound -lwinmm -lksuser -lshlwapi -lmfplat -lmfuuid -lwmcodecdspuuid -ldbghelp -lcrypt32 -lbcrypt
endif

# Some libraries aren't needed by plugins and might conflict with DAWs that load libRack, so make their symbols local to libRack instead of global (default).
# --exclude-libs is unavailable on Apple ld
ifndef ARCH_MAC
	LDFLAGS += -Wl,--exclude-libs,libzstd.a
	LDFLAGS += -Wl,--exclude-libs,libarchive.a
	LDFLAGS += -Wl,--exclude-libs,librtmidi.a
	LDFLAGS += -Wl,--exclude-libs,librtaudio.a
endif

include compile.mk

# Standalone adapter

STANDALONE_SOURCES += adapters/standalone.cpp

ifdef ARCH_LIN
	STANDALONE_TARGET := Rack
	STANDALONE_LDFLAGS += -static-libstdc++ -static-libgcc
	STANDALONE_LDFLAGS += -Wl,-rpath=.
endif
ifdef ARCH_MAC
	STANDALONE_TARGET := Rack
	STANDALONE_LDFLAGS += -stdlib=libc++
endif
ifdef ARCH_WIN
	STANDALONE_TARGET := Rack.exe
	STANDALONE_LDFLAGS += -mwindows
	# 1MiB stack size to match MSVC
	STANDALONE_LDFLAGS += -Wl,--stack,0x100000
	STANDALONE_OBJECTS += build/Rack.res
endif

STANDALONE_OBJECTS += $(TARGET)

$(STANDALONE_TARGET): $(STANDALONE_SOURCES) $(STANDALONE_OBJECTS)
	$(CXX) $(CXXFLAGS) -o $@ $^ $(STANDALONE_LDFLAGS)

# MCP stdio bridge
MCP_BRIDGE := rack-mcp
ifdef ARCH_WIN
MCP_LDFLAGS := -lws2_32
else
MCP_LDFLAGS := -lpthread
endif

$(MCP_BRIDGE): adapters/mcp/rack-mcp.cpp
	$(CXX) $(CXXFLAGS) -o $@ $< $(MCP_LDFLAGS)

mcp: $(MCP_BRIDGE)

# Editor unit tests (pure model, no Rack/GUI dependencies)
EDITOR_TEST := build/tests/code_editor_model_test
$(EDITOR_TEST): tests/code_editor_model_test.cpp src/app/CodeEditorModel.cpp include/app/CodeEditorModel.hpp
	@mkdir -p $(@D)
	$(CXX) -std=c++11 -O2 -Wall -Wextra -Iinclude -o $@ tests/code_editor_model_test.cpp src/app/CodeEditorModel.cpp

# Module browser search helpers (pure, no Rack/GUI dependencies)
BROWSER_SEARCH_TEST := build/tests/browser_search_test
$(BROWSER_SEARCH_TEST): tests/browser_search_test.cpp src/app/BrowserSearch.cpp src/app/BrowserSearch.hpp
	@mkdir -p $(@D)
	$(CXX) -std=c++11 -O2 -Wall -Wextra -Isrc/app -o $@ tests/browser_search_test.cpp src/app/BrowserSearch.cpp

# Module browser indexed search engine (pure C++).
BROWSER_INDEX_TEST := build/tests/browser_search_index_test
$(BROWSER_INDEX_TEST): tests/browser_search_index_test.cpp src/app/BrowserSearchIndex.cpp src/app/BrowserSearchIndex.hpp
	@mkdir -p $(@D)
	$(CXX) -std=c++11 -O2 -Wall -Wextra -Isrc/app -o $@ tests/browser_search_index_test.cpp src/app/BrowserSearchIndex.cpp

BROWSER_SEARCH_BENCH := build/tests/browser_search_bench
$(BROWSER_SEARCH_BENCH): tests/browser_search_bench.cpp src/app/BrowserSearchIndex.cpp src/app/BrowserSearchIndex.hpp tests/data/browser_models.tsv
	@mkdir -p $(@D)
	$(CXX) -std=c++11 -O2 -Wall -Wextra -Isrc/app -o $@ tests/browser_search_bench.cpp src/app/BrowserSearchIndex.cpp

NAV_TEST := build/tests/navigation_test
$(NAV_TEST): tests/navigation_test.cpp src/app/Navigation.cpp include/app/Navigation.hpp
	@mkdir -p $(@D)
	$(CXX) -std=c++11 -O2 -Wall -Wextra -Iinclude -Idep/include -o $@ tests/navigation_test.cpp src/app/Navigation.cpp

NAV_STORE_TEST := build/tests/navigation_store_test
$(NAV_STORE_TEST): tests/navigation_store_test.cpp src/app/NavigationStore.cpp src/app/NavigationStore.hpp src/app/Navigation.cpp include/app/Navigation.hpp
	@mkdir -p $(@D)
	$(CXX) -std=c++11 -O2 -Wall -Wextra -Iinclude -Idep/include -Isrc/app -o $@ tests/navigation_store_test.cpp src/app/NavigationStore.cpp src/app/Navigation.cpp

ABI_SETTINGS_TEST := build/tests/abi_settings_symbols_test
$(ABI_SETTINGS_TEST): tests/abi_settings_symbols_test.cpp $(TARGET)
	@mkdir -p $(@D)
	$(CXX) -std=c++11 $(if $(ARCH_MAC),-stdlib=libc++) -Iinclude -Idep/include -o $@ tests/abi_settings_symbols_test.cpp $(TARGET) -Wl,-rpath,$(abspath .)

MULTIINSTANCE_INPUT_TEST := build/tests/multiinstance_input_test
$(MULTIINSTANCE_INPUT_TEST): tests/multiinstance_input_test.cpp src/keyboard.cpp src/midi.cpp src/internal_hooks.hpp src/midi_internal.hpp $(TARGET)
	@mkdir -p $(@D)
	$(CXX) -std=c++11 -O2 -Wall -Wextra -Wno-unused-parameter $(if $(ARCH_MAC),-stdlib=libc++) -Iinclude -Idep/include -o $@ tests/multiinstance_input_test.cpp src/keyboard.cpp src/midi.cpp $(TARGET) -Wl,-rpath,$(abspath .)

ATOMICFILE_TEST := build/tests/atomicfile_test
$(ATOMICFILE_TEST): tests/atomicfile_test.cpp src/app/AtomicFile.cpp src/app/AtomicFile.hpp
	@mkdir -p $(@D)
	$(CXX) -std=c++11 -O2 -Wall -Wextra $(if $(ARCH_MAC),-stdlib=libc++) -Isrc/app -Iinclude -Idep/include -o $@ tests/atomicfile_test.cpp src/app/AtomicFile.cpp -lpthread

ABI_LAYOUT_TEST := build/tests/abi_layout_test
$(ABI_LAYOUT_TEST): tests/abi_layout_test.cpp $(TARGET)
	@mkdir -p $(@D)
	$(CXX) -std=c++11 -O2 -Wno-invalid-offsetof $(if $(ARCH_MAC),-stdlib=libc++) -Iinclude -Idep/include -o $@ tests/abi_layout_test.cpp $(TARGET) -Wl,-rpath,$(abspath .)

THUMBNAIL_TEST := build/tests/thumbnail_test
$(THUMBNAIL_TEST): tests/thumbnail_test.cpp src/thumbnail_internal.hpp src/system_internal.hpp $(TARGET)
	@mkdir -p $(@D)
	$(CXX) -std=c++11 -O2 -Wall -Wextra $(if $(ARCH_MAC),-stdlib=libc++) -Isrc -Iinclude -Idep/include -o $@ tests/thumbnail_test.cpp $(TARGET) -Wl,-rpath,$(abspath .)

THUMBNAIL_RENDER_TEST := build/tests/thumbnail_render_test
$(THUMBNAIL_RENDER_TEST): tests/thumbnail_render_test.cpp src/thumbnail_internal.hpp src/system_internal.hpp $(TARGET)
	@mkdir -p $(@D)
	$(CXX) -std=c++11 -O2 -Wall -Wextra -Wno-unused-function -Wno-unused-parameter $(if $(ARCH_MAC),-stdlib=libc++) -Isrc -Iinclude -Idep/include -o $@ tests/thumbnail_render_test.cpp $(TARGET) -Wl,-rpath,$(abspath .)

MONAD_TEST := build/tests/monad_test
$(MONAD_TEST): tests/monad_test.cpp src/engine/Monad.hpp src/engine/Monad.cpp $(TARGET)
	@mkdir -p $(@D)
	$(CXX) -std=c++11 -O2 -Wall -Wextra -Wno-unused-parameter $(if $(ARCH_MAC),-stdlib=libc++) -Iinclude -Idep/include -o $@ tests/monad_test.cpp $(TARGET) -Wl,-rpath,$(abspath .)

MONAD_PANEL_MODEL_TEST := build/tests/monad_panel_model_test
$(MONAD_PANEL_MODEL_TEST): tests/monad_panel_model_test.cpp src/app/MonadPanelModel.cpp src/app/MonadPanelModel.hpp
	@mkdir -p $(@D)
	$(CXX) -std=c++11 -O2 -Wall -Wextra -Isrc/app -Iinclude -o $@ tests/monad_panel_model_test.cpp src/app/MonadPanelModel.cpp

test: $(EDITOR_TEST) $(BROWSER_SEARCH_TEST) $(BROWSER_INDEX_TEST) $(BROWSER_SEARCH_BENCH) $(NAV_TEST) $(NAV_STORE_TEST) $(ABI_SETTINGS_TEST) $(ABI_LAYOUT_TEST) $(MULTIINSTANCE_INPUT_TEST) $(ATOMICFILE_TEST) $(THUMBNAIL_TEST) $(THUMBNAIL_RENDER_TEST) $(MONAD_TEST) $(MONAD_PANEL_MODEL_TEST) rack-mcp
	./$(EDITOR_TEST)
	./$(BROWSER_SEARCH_TEST)
	./$(BROWSER_INDEX_TEST)
	./$(BROWSER_SEARCH_BENCH) tests/data/browser_models.tsv
	./$(NAV_TEST)
	./$(NAV_STORE_TEST)
	./$(ABI_SETTINGS_TEST)
	./$(ABI_LAYOUT_TEST)
	./$(MULTIINSTANCE_INPUT_TEST)
	./$(ATOMICFILE_TEST)
	./$(THUMBNAIL_TEST)
	./$(THUMBNAIL_RENDER_TEST)
	./$(MONAD_TEST)
	./$(MONAD_PANEL_MODEL_TEST)
	python3 tests/static_global_scan.py
	./tests/mcp_discovery_test.sh ./rack-mcp

test-thumbnail-render: $(THUMBNAIL_RENDER_TEST)
	./$(THUMBNAIL_RENDER_TEST)

test-abi: $(ABI_SETTINGS_TEST)
	./$(ABI_SETTINGS_TEST)

bench-browser: $(BROWSER_SEARCH_BENCH)
	./$(BROWSER_SEARCH_BENCH) tests/data/browser_models.tsv

EDITOR_BENCH := build/tests/code_editor_benchmark
$(EDITOR_BENCH): tests/code_editor_benchmark.cpp src/app/CodeEditorModel.cpp include/app/CodeEditorModel.hpp
	@mkdir -p $(@D)
	$(CXX) -std=c++11 -O2 -Wall -Wextra -Iinclude -o $@ tests/code_editor_benchmark.cpp src/app/CodeEditorModel.cpp

bench-editor: $(EDITOR_BENCH)
	./$(EDITOR_BENCH)

# VST3 adapter

VST3SDK_DIR ?= dep/vst3sdk
VST3_BUILD_DIR ?= adapters/vst3/build
VST3_RESOURCES_DIR ?= $(abspath .)
VST3_TARGET ?= $(VST3_BUILD_DIR)/VST3/Release/RackVST3.vst3

vst3: $(TARGET)
	cmake -S adapters/vst3 -B "$(VST3_BUILD_DIR)" \
		-DCMAKE_BUILD_TYPE=Release \
		-DRACK_DIR="$(abspath .)" \
		-DRACK_LIB="$(abspath $(TARGET))" \
		-DRACK_RESOURCES_DIR="$(VST3_RESOURCES_DIR)" \
		-DVST3SDK_DIR="$(abspath $(VST3SDK_DIR))"
	cmake --build "$(VST3_BUILD_DIR)" --target RackVST3 -j

vst3-install: vst3
	sh adapters/vst3/install.sh "$(VST3_TARGET)"

vst3-clean:
	rm -rf "$(VST3_BUILD_DIR)"


# Convenience targets

all: $(TARGET) $(STANDALONE_TARGET) $(MCP_BRIDGE)

dep:
	$(MAKE) -C dep

cleandep:
	$(MAKE) -C dep clean

run: $(STANDALONE_TARGET)
	./$< -d

runr: $(STANDALONE_TARGET)
	./$<

debug: $(STANDALONE_TARGET)
ifdef ARCH_MAC
	lldb -- ./$< -d
endif
ifdef ARCH_WIN
	gdb --args ./$< -d
endif
ifdef ARCH_LIN
	gdb --args ./$< -d
endif

perf: $(STANDALONE_TARGET)
	# Requires perf
	perf record --call-graph dwarf -o perf.data ./$< -d
	# Analyze with hotspot (https://github.com/KDAB/hotspot) for example
	hotspot perf.data
	rm perf.data

VALGRIND_FLAGS += --gen-suppressions=all
VALGRIND_FLAGS += --suppressions=valgrind.supp
VALGRIND_FLAGS += --leak-check=full
VALGRIND_FLAGS += --track-origins=yes
VALGRIND_FLAGS += --exit-on-first-error=yes
valgrind: $(STANDALONE_TARGET)
	valgrind $(VALGRIND_FLAGS) ./$< -d

clean:
	rm -rfv build dist $(TARGET) $(STANDALONE_TARGET) $(MCP_BRIDGE) *.a
	rm -rfv "$(VST3_BUILD_DIR)"

# Windows resources
build/%.res: %.rc
ifdef ARCH_WIN
	windres $^ -O coff -o $@
endif


# Plugin helper
plugins:
ifdef CMD
	for f in plugins/*; do (cd "$$f" && $(CMD)); done
else
	for f in plugins/*; do $(MAKE) -C "$$f"; done
endif


# The following targets are not supported for public use

DIST_NAME = Rack$(RACK_EDITION)-$(RACK_VERSION)-$(ARCH_NAME)
ifdef ARCH_MAC
	DIST_BUNDLE := VCV Rack $(RACK_VERSION_MAJOR) $(RACK_EDITION).app
else
	DIST_DIR := Rack$(RACK_VERSION_MAJOR)$(RACK_EDITION)
endif
FUNDAMENTAL_VERSION ?= 2.6.4
FUNDAMENTAL_FILENAME := Fundamental-$(FUNDAMENTAL_VERSION)-$(ARCH_NAME).vcvplugin
DIST_MD := $(wildcard *.md)
DIST_HTML := $(patsubst %.md, build/%.html, $(DIST_MD))
DIST_RES := res cacert.pem Core.json template.vcv LICENSE-GPLv3.txt $(DIST_HTML) translations $(FUNDAMENTAL_FILENAME)
DIST_SDK_DIR := Rack-SDK
DIST_SDK = Rack-SDK-$(RACK_VERSION)-$(ARCH_NAME).zip


$(FUNDAMENTAL_FILENAME):
	curl -o "$(FUNDAMENTAL_FILENAME)" "https://api.vcvrack.com/download?slug=Fundamental&version=$(FUNDAMENTAL_VERSION)&arch=$(ARCH_NAME)"


dist: $(TARGET) $(STANDALONE_TARGET) $(DIST_HTML) $(FUNDAMENTAL_FILENAME)
	mkdir -p dist
ifdef ARCH_LIN
	mkdir -p dist/"$(DIST_DIR)"
	cp $(TARGET) dist/"$(DIST_DIR)"/
	cp $(STANDALONE_TARGET) dist/"$(DIST_DIR)"/
	$(STRIP) -s dist/"$(DIST_DIR)"/$(TARGET)
	$(STRIP) -s dist/"$(DIST_DIR)"/$(STANDALONE_TARGET)
	# Manually check that no nonstandard shared libraries are linked
	ldd dist/"$(DIST_DIR)"/$(TARGET)
	ldd dist/"$(DIST_DIR)"/$(STANDALONE_TARGET)
	# Copy resources
	cp -R $(DIST_RES) dist/"$(DIST_DIR)"/
endif
ifdef ARCH_MAC
	mkdir -p dist/"$(DIST_BUNDLE)"
	mkdir -p dist/"$(DIST_BUNDLE)"/Contents
	mkdir -p dist/"$(DIST_BUNDLE)"/Contents/Resources
	mkdir -p dist/"$(DIST_BUNDLE)"/Contents/MacOS
	cp $(TARGET) dist/"$(DIST_BUNDLE)"/Contents/Resources/
	cp $(STANDALONE_TARGET) dist/"$(DIST_BUNDLE)"/Contents/MacOS/
	$(STRIP) -S dist/"$(DIST_BUNDLE)"/Contents/Resources/$(TARGET)
	$(STRIP) -S dist/"$(DIST_BUNDLE)"/Contents/MacOS/$(STANDALONE_TARGET)
	install_name_tool -change $(TARGET) @executable_path/../Resources/$(TARGET) dist/"$(DIST_BUNDLE)"/Contents/MacOS/$(STANDALONE_TARGET)
	# Manually check that no nonstandard shared libraries are linked
	otool -L dist/"$(DIST_BUNDLE)"/Contents/Resources/$(TARGET)
	otool -L dist/"$(DIST_BUNDLE)"/Contents/MacOS/$(STANDALONE_TARGET)
	# Copy resources
	cp Info.plist dist/"$(DIST_BUNDLE)"/Contents/
	$(SED) 's/{RACK_VERSION}/$(RACK_VERSION)/g' dist/"$(DIST_BUNDLE)"/Contents/Info.plist
	cp -R icon.icns dist/"$(DIST_BUNDLE)"/Contents/Resources/
	cp -R $(DIST_RES) dist/"$(DIST_BUNDLE)"/Contents/Resources/
endif
ifdef ARCH_WIN
	mkdir -p dist/"$(DIST_DIR)"
	cp $(TARGET) dist/"$(DIST_DIR)"/
	cp $(STANDALONE_TARGET) dist/"$(DIST_DIR)"/
	$(STRIP) -s dist/"$(DIST_DIR)"/$(TARGET)
	$(STRIP) -s dist/"$(DIST_DIR)"/$(STANDALONE_TARGET)
	# Copy resources
	cp -R $(DIST_RES) dist/"$(DIST_DIR)"/
	cp /mingw64/bin/libwinpthread-1.dll dist/"$(DIST_DIR)"/
	cp /mingw64/bin/libstdc++-6.dll dist/"$(DIST_DIR)"/
	cp /mingw64/bin/libgcc_s_seh-1.dll dist/"$(DIST_DIR)"/
endif


sdk: $(DIST_HTML)
	mkdir -p dist/$(DIST_SDK_DIR)
	cp -R include *.mk helper.py $(DIST_HTML) dist/$(DIST_SDK_DIR)/
	mkdir -p dist/$(DIST_SDK_DIR)/dep
	cp -R dep/include dist/$(DIST_SDK_DIR)/dep/
ifdef ARCH_LIN
	cp $(TARGET) dist/$(DIST_SDK_DIR)/
	$(STRIP) -s dist/$(DIST_SDK_DIR)/$(TARGET)
endif
ifdef ARCH_MAC
	cp $(TARGET) dist/$(DIST_SDK_DIR)/
	$(STRIP) -S dist/$(DIST_SDK_DIR)/$(TARGET)
endif
ifdef ARCH_WIN
	cp $(TARGET).a dist/$(DIST_SDK_DIR)/
endif
	# SDK
	cd dist && zip -q -9 -r $(DIST_SDK) $(DIST_SDK_DIR)


package:
ifdef ARCH_LIN
	# Make ZIP
	cd dist && zip -q -9 -r $(DIST_NAME).zip "$(DIST_DIR)"
endif
ifdef ARCH_MAC
	# Clean up and sign bundle
	xattr -cr dist/"$(DIST_BUNDLE)"
	codesign --verbose --sign "Developer ID Application: Andrew Belt (V8SW9J626X)" --options runtime --entitlements Entitlements.plist --timestamp --deep dist/"$(DIST_BUNDLE)"/Contents/Resources/$(TARGET) dist/"$(DIST_BUNDLE)"
	codesign --verify --deep --strict --verbose=2 dist/"$(DIST_BUNDLE)"
	# Make standalone PKG
	mkdir -p dist/Component
	cp -R dist/"$(DIST_BUNDLE)" dist/Component/
	pkgbuild --identifier com.vcvrack.rack2 --component-plist Component.plist --root dist/Component --install-location /Applications dist/Component.pkg
	# Make PKG
	productbuild --distribution Distribution.xml --package-path dist dist/$(DIST_NAME).pkg
	productsign --sign "Developer ID Installer: Andrew Belt (V8SW9J626X)" dist/$(DIST_NAME).pkg dist/$(DIST_NAME)-signed.pkg
	mv dist/$(DIST_NAME)-signed.pkg dist/$(DIST_NAME).pkg
endif
ifdef ARCH_WIN
	# Make NSIS installer
	# pacman -S mingw-w64-x86_64-nsis
	makensis -DRACK_VERSION_MAJOR=$(RACK_VERSION_MAJOR) -DRACK_VERSION=$(RACK_VERSION) "-XOutFile dist/$(DIST_NAME).exe" installer.nsi
endif


lipo:
ifndef OTHER_RACK_DIR
	$(error OTHER_RACK_DIR not defined)
endif
ifdef ARCH_MAC
	# App bundle
	lipo -create -output dist/"$(DIST_BUNDLE)"/Contents/Resources/$(TARGET) dist/"$(DIST_BUNDLE)"/Contents/Resources/$(TARGET) $(OTHER_RACK_DIR)/dist/"$(DIST_BUNDLE)"/Contents/Resources/$(TARGET)
	lipo -create -output dist/"$(DIST_BUNDLE)"/Contents/MacOS/$(STANDALONE_TARGET) dist/"$(DIST_BUNDLE)"/Contents/MacOS/$(STANDALONE_TARGET) $(OTHER_RACK_DIR)/dist/"$(DIST_BUNDLE)"/Contents/MacOS/$(STANDALONE_TARGET)
	# Fundamental package
	cp $(OTHER_RACK_DIR)/dist/"$(DIST_BUNDLE)"/Contents/Resources/Fundamental-*.vcvplugin dist/"$(DIST_BUNDLE)"/Contents/Resources/
endif


notarize:
ifdef ARCH_MAC
	# Submit installer package to Apple
	xcrun notarytool submit --keychain-profile "VCV" --wait dist/$(DIST_NAME).pkg
	# Mark app as notarized
	xcrun stapler staple dist/$(DIST_NAME).pkg
	# Check notarization
	stapler validate dist/$(DIST_NAME).pkg
endif


install: uninstall
ifdef ARCH_MAC
	sudo installer -pkg dist/$(DIST_NAME).pkg -target /
endif


uninstall:
ifdef ARCH_MAC
	sudo rm -rf /Applications/"$(DIST_BUNDLE)"
endif


cleandist:
	rm -rfv dist


.DEFAULT_GOAL := all
.PHONY: all dep run debug clean plugins dist sdk package lipo notarize vst3 vst3-install vst3-clean mcp
