cmake_minimum_required(VERSION 3.25)

# Standalone build for the VST3 adapter. Rack itself stays built by its own
# Makefile (libRack); this project only compiles the adapter and packages a
# self-contained .vst3 bundle containing libRack and Rack's resources.
#
# Example (macOS, from the Rack repository root, after `make`):
#   cmake -S adapters/vst3 -B adapters/vst3/build \
#         -DRACK_LIB=$PWD/libRack.dylib \
#         -DRACK_RESOURCES_DIR=$PWD \
#         -DVST3SDK_DIR=$PWD/dep/vst3sdk
#   cmake --build adapters/vst3/build -j

project(RackVST3 VERSION 2.6.6 LANGUAGES C CXX)

if(APPLE)
	enable_language(OBJCXX)
endif()

set(RACK_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../.." CACHE PATH "Rack source root")
get_filename_component(RACK_DIR "${RACK_DIR}" ABSOLUTE)

set(VST3SDK_DIR "" CACHE PATH "VST3 SDK root (contains pluginterfaces, public.sdk, base, cmake)")
if(NOT VST3SDK_DIR AND DEFINED ENV{VST3SDK_DIR})
	set(VST3SDK_DIR "$ENV{VST3SDK_DIR}")
endif()
if(NOT VST3SDK_DIR)
	set(VST3SDK_DIR "${RACK_DIR}/dep/vst3sdk")
endif()
get_filename_component(VST3SDK_DIR "${VST3SDK_DIR}" ABSOLUTE)
if(NOT EXISTS "${VST3SDK_DIR}/pluginterfaces")
	message(FATAL_ERROR "VST3 SDK not found at ${VST3SDK_DIR}. Clone steinbergmedia/vst3sdk (v3.8.1+) with submodules there or pass -DVST3SDK_DIR=...")
endif()

set(RACK_LIB "" CACHE FILEPATH "Path to libRack shared library")
if(NOT RACK_LIB)
	if(APPLE)
		set(RACK_LIB "${RACK_DIR}/libRack.dylib")
	elseif(WIN32)
		set(RACK_LIB "${RACK_DIR}/libRack.dll")
	else()
		set(RACK_LIB "${RACK_DIR}/libRack.so")
	endif()
endif()
if(NOT EXISTS "${RACK_LIB}")
	message(FATAL_ERROR "libRack not found at ${RACK_LIB}. Build Rack first or pass -DRACK_LIB=...")
endif()

set(RACK_RESOURCES_DIR "${RACK_DIR}" CACHE PATH "Directory containing Rack resources (res/, Core.json, template.vcv, ...)")
get_filename_component(RACK_RESOURCES_DIR "${RACK_RESOURCES_DIR}" ABSOLUTE)

# Keep the SDK minimal: no VSTGUI, no examples, no validator post-build, no
# plugin link in the user's VST3 folder.
set(SMTG_ENABLE_VSTGUI_SUPPORT OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VST3_PLUGIN_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SMTG_ENABLE_VST3_HOSTING_EXAMPLES OFF CACHE BOOL "" FORCE)
set(SMTG_CREATE_PLUGIN_LINK OFF CACHE BOOL "" FORCE)
set(SMTG_RUN_VST_VALIDATOR OFF CACHE BOOL "" FORCE)
set(SMTG_CREATE_MODULE_INFO OFF CACHE BOOL "" FORCE)
set(SMTG_CXX_STANDARD 17 CACHE STRING "" FORCE)

add_subdirectory("${VST3SDK_DIR}" "${CMAKE_BINARY_DIR}/vst3sdk" EXCLUDE_FROM_ALL)

set(RACK_VST3_SOURCES
	src/entry.cpp
	src/plugin.cpp
	src/instance.cpp
	src/runtime.cpp
	src/parameter_surface.cpp
	src/audio_driver.cpp
	src/midi_driver.cpp
	"${VST3SDK_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp"
)

if(APPLE)
	list(APPEND RACK_VST3_SOURCES src/editor_mac.mm)
else()
	list(APPEND RACK_VST3_SOURCES src/editor_other.cpp)
endif()

# smtg_add_vst3plugin() calls smtg_target_add_library_main() only when
# public_sdk_SOURCE_DIR is visible in the calling scope (it is normally set by
# the SDK's top-level CMakeLists, which runs in a subdirectory here).
set(public_sdk_SOURCE_DIR "${VST3SDK_DIR}/public.sdk")
smtg_add_vst3plugin(RackVST3 PACKAGE_NAME "RackVST3" SOURCES_LIST ${RACK_VST3_SOURCES})

set_target_properties(RackVST3 PROPERTIES
	C_VISIBILITY_PRESET hidden
	CXX_VISIBILITY_PRESET hidden
	VISIBILITY_INLINES_HIDDEN ON
)

target_include_directories(RackVST3 PRIVATE
	"${RACK_DIR}/include"
	"${RACK_DIR}/src"
	"${RACK_DIR}/dep/include"
	"${CMAKE_CURRENT_SOURCE_DIR}/src"
)

target_compile_features(RackVST3 PRIVATE cxx_std_17)
target_compile_options(RackVST3 PRIVATE
	-fvisibility=hidden
	-Wno-deprecated-declarations
	-Wno-unused-parameter
	-Wno-pragma-pack
)

if(APPLE)
	set_source_files_properties(src/editor_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
	target_compile_options(RackVST3 PRIVATE -Wno-deprecated-declarations -Wno-unguarded-availability-new)
	target_link_options(RackVST3 PRIVATE
		"-Wl,-exported_symbols_list,${VST3SDK_DIR}/public.sdk/source/main/macexport.exp"
	)
	# The SDK's smtg_target_set_bundle() only fills CMake's bundle properties
	# when using the Xcode generator. With Ninja/Makefiles the generated
	# Info.plist has empty name/identifier/version and package type APPL, which
	# makes Finder treat the .vst3 as an ordinary folder. Use our own complete
	# bundle Info.plist instead.
	set_target_properties(RackVST3 PROPERTIES
		MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist"
	)
endif()

target_link_libraries(RackVST3 PRIVATE sdk "${RACK_LIB}")

if(APPLE)
	target_link_libraries(RackVST3 PRIVATE
		"-framework Cocoa"
		"-framework OpenGL"
		"-framework CoreVideo"
		"-framework CoreAudio"
		"-framework CoreMIDI"
		"-framework IOKit"
		"-framework SystemConfiguration"
		"-framework AVFoundation"
	)
	target_link_options(RackVST3 PRIVATE "-Wl,-rpath,@loader_path/../Resources")
	smtg_target_set_bundle(RackVST3
		BUNDLE_IDENTIFIER "com.rack.vst3.rack"
		COMPANY_NAME "Rack"
	)
elseif(UNIX)
	target_link_options(RackVST3 PRIVATE "-Wl,-rpath,$ORIGIN/../Resources")
endif()

# Copy libRack and Rack resources into the VST3 bundle next to the plugin binary.
get_target_property(RACK_VST3_PACKAGE_PATH RackVST3 SMTG_PLUGIN_PACKAGE_PATH)
if(APPLE)
	set(RACK_VST3_RESOURCES_DIR "${RACK_VST3_PACKAGE_PATH}/Contents/Resources")
	set(RACK_VST3_LIB_NAME "libRack.dylib")
elseif(WIN32)
	set(RACK_VST3_RESOURCES_DIR "${RACK_VST3_PACKAGE_PATH}/Contents/Resources")
	set(RACK_VST3_LIB_NAME "libRack.dll")
else()
	set(RACK_VST3_RESOURCES_DIR "${RACK_VST3_PACKAGE_PATH}/Contents/Resources")
	set(RACK_VST3_LIB_NAME "libRack.so")
endif()

add_custom_command(TARGET RackVST3 POST_BUILD
	COMMAND ${CMAKE_COMMAND} -E make_directory "${RACK_VST3_RESOURCES_DIR}"
	COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RACK_LIB}" "${RACK_VST3_RESOURCES_DIR}/${RACK_VST3_LIB_NAME}"
	COMMAND ${CMAKE_COMMAND} -E copy_directory "${RACK_RESOURCES_DIR}/res" "${RACK_VST3_RESOURCES_DIR}/res"
	COMMAND ${CMAKE_COMMAND} -E copy_directory "${RACK_RESOURCES_DIR}/translations" "${RACK_VST3_RESOURCES_DIR}/translations"
	COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RACK_RESOURCES_DIR}/Core.json" "${RACK_VST3_RESOURCES_DIR}/Core.json"
	COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RACK_RESOURCES_DIR}/template.vcv" "${RACK_VST3_RESOURCES_DIR}/template.vcv"
	COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RACK_RESOURCES_DIR}/cacert.pem" "${RACK_VST3_RESOURCES_DIR}/cacert.pem"
	COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RACK_RESOURCES_DIR}/LICENSE-GPLv3.txt" "${RACK_VST3_RESOURCES_DIR}/LICENSE-GPLv3.txt"
	COMMENT "Packaging Rack VST3 bundle resources"
)

if(WIN32)
	# Keep a copy next to the plugin binary as well: some hosts load VST3
	# modules without adding Contents/Resources to the DLL search path.
	get_target_property(RACK_VST3_BINARY_DIR RackVST3 SMTG_PLUGIN_BINARY_DIR)
	add_custom_command(TARGET RackVST3 POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RACK_LIB}" "${RACK_VST3_BINARY_DIR}/${RACK_VST3_LIB_NAME}"
		COMMENT "Copying libRack next to the Windows VST3 binary"
	)
endif()

# Copy optional Fundamental package(s) so the default template works out of the box.
file(GLOB RACK_FUNDAMENTAL_PACKAGES "${RACK_RESOURCES_DIR}/Fundamental-*.vcvplugin")
if(RACK_FUNDAMENTAL_PACKAGES)
	add_custom_command(TARGET RackVST3 POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E copy_if_different ${RACK_FUNDAMENTAL_PACKAGES} "${RACK_VST3_RESOURCES_DIR}/"
		COMMENT "Copying Fundamental package into Rack VST3 bundle"
	)
endif()

# Optional ad-hoc signing of the complete bundle on macOS (the SDK signs the
# binary itself; the nested libRack and resources must be valid for the host).
if(APPLE)
	# libRack's install name is the bare "libRack.dylib" (published .vcvplugin
	# binaries link to /tmp/Rack2/libRack.dylib). Point our own dependency
	# explicitly at the copy inside the bundle so dyld never picks another
	# libRack from the current directory or from a standalone Rack install.
	add_custom_command(TARGET RackVST3 POST_BUILD
		COMMAND install_name_tool -change libRack.dylib "@loader_path/../Resources/libRack.dylib" "$<TARGET_FILE:RackVST3>"
		COMMENT "Fixing libRack dependency path in RackVST3"
	)
	add_custom_command(TARGET RackVST3 POST_BUILD
		COMMAND codesign --force --deep --sign - "${RACK_VST3_PACKAGE_PATH}"
		COMMENT "Ad-hoc signing RackVST3.vst3"
	)
endif()

# MI-14: per-instance helper process. It links libRack and runs one RackInstance
# (Context/Scene/Document/plugin registry/browser/MCP/logger) outside the DAW.
set(RACK_VST3_HOST_SOURCES
	src/host.cpp
	src/instance.cpp
	src/runtime.cpp
	src/parameter_surface.cpp
	src/audio_driver.cpp
	src/midi_driver.cpp
	src/ipc.cpp
	src/editor_other.cpp
)
add_executable(rack-vst3-host ${RACK_VST3_HOST_SOURCES})
target_include_directories(rack-vst3-host PRIVATE
	"${RACK_DIR}/include"
	"${RACK_DIR}/src"
	"${RACK_DIR}/dep/include"
	"${CMAKE_CURRENT_SOURCE_DIR}/src"
	"${VST3SDK_DIR}"
)
target_compile_features(rack-vst3-host PRIVATE cxx_std_17)
target_compile_options(rack-vst3-host PRIVATE
	-Wno-deprecated-declarations
	-Wno-unused-parameter
	-Wno-pragma-pack
)
target_link_libraries(rack-vst3-host PRIVATE "${RACK_LIB}")
if(APPLE)
	target_link_libraries(rack-vst3-host PRIVATE
		"-framework Cocoa"
		"-framework Accelerate"
		"-framework OpenGL"
		"-framework CoreVideo"
		"-framework CoreAudio"
		"-framework CoreMIDI"
		"-framework IOKit"
		"-framework SystemConfiguration"
		"-framework AVFoundation"
	)
	target_link_options(rack-vst3-host PRIVATE "-Wl,-rpath,@executable_path/../Resources")
	target_link_libraries(rack-vst3-host PRIVATE sandbox)
	add_custom_command(TARGET rack-vst3-host POST_BUILD
		COMMAND install_name_tool -change libRack.dylib "@executable_path/../Resources/libRack.dylib" "$<TARGET_FILE:rack-vst3-host>"
		COMMENT "Fixing libRack dependency path in rack-vst3-host"
	)
elseif(UNIX)
	target_link_options(rack-vst3-host PRIVATE "-Wl,-rpath,$ORIGIN/../Resources")
endif()

# MI-14: process-isolated proxy VST3 bundle. It intentionally does NOT link
# libRack or Rack headers: all Rack/libRack/plugin code runs in
# rack-vst3-host (one helper process per component instance).
set(RACK_VST3_PROXY_SOURCES
	src/entry_proxy.cpp
	src/proxy_plugin.cpp
	src/ipc.cpp
	"${VST3SDK_DIR}/public.sdk/source/vst/vstsinglecomponenteffect.cpp"
)
if(APPLE)
	list(APPEND RACK_VST3_PROXY_SOURCES src/editor_proxy_mac.mm)
else()
	list(APPEND RACK_VST3_PROXY_SOURCES src/editor_proxy_other.cpp)
endif()
smtg_add_vst3plugin(RackVST3Isolated PACKAGE_NAME "RackVST3Isolated" SOURCES_LIST ${RACK_VST3_PROXY_SOURCES})
add_dependencies(RackVST3Isolated rack-vst3-host)
set_target_properties(RackVST3Isolated PROPERTIES
	C_VISIBILITY_PRESET hidden
	CXX_VISIBILITY_PRESET hidden
	VISIBILITY_INLINES_HIDDEN ON
)
target_include_directories(RackVST3Isolated PRIVATE
	"${CMAKE_CURRENT_SOURCE_DIR}/src"
	"${RACK_DIR}/dep/include"
	"${VST3SDK_DIR}"
)
target_compile_features(RackVST3Isolated PRIVATE cxx_std_17)
target_compile_options(RackVST3Isolated PRIVATE
	-fvisibility=hidden
	-Wno-deprecated-declarations
	-Wno-unused-parameter
	-Wno-pragma-pack
)
if(APPLE)
	set_source_files_properties(src/editor_proxy_mac.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
	target_compile_options(RackVST3Isolated PRIVATE -Wno-deprecated-declarations -Wno-unguarded-availability-new)
	target_link_options(RackVST3Isolated PRIVATE
		"-Wl,-exported_symbols_list,${VST3SDK_DIR}/public.sdk/source/main/macexport.exp"
	)
	set_target_properties(RackVST3Isolated PROPERTIES
		MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/InfoIsolated.plist"
	)
endif()
target_link_libraries(RackVST3Isolated PRIVATE sdk)
if(APPLE)
	target_link_libraries(RackVST3Isolated PRIVATE
		"-framework Cocoa"
		"-framework QuartzCore"
		"-framework CoreGraphics"
		"-framework CoreFoundation"
	)
	smtg_target_set_bundle(RackVST3Isolated
		BUNDLE_IDENTIFIER "com.rack.vst3.rack.isolated"
		COMPANY_NAME "Rack"
	)
endif()

get_target_property(RACK_VST3_ISOLATED_PACKAGE_PATH RackVST3Isolated SMTG_PLUGIN_PACKAGE_PATH)
if(APPLE)
	set(RACK_VST3_ISOLATED_RESOURCES_DIR "${RACK_VST3_ISOLATED_PACKAGE_PATH}/Contents/Resources")
	set(RACK_VST3_ISOLATED_MACOS_DIR "${RACK_VST3_ISOLATED_PACKAGE_PATH}/Contents/MacOS")
else()
	set(RACK_VST3_ISOLATED_RESOURCES_DIR "${RACK_VST3_ISOLATED_PACKAGE_PATH}/Contents/Resources")
	set(RACK_VST3_ISOLATED_MACOS_DIR "${RACK_VST3_ISOLATED_PACKAGE_PATH}/Contents/MacOS")
endif()
if(APPLE)
	# Host binary lives inside the bundle, next to the proxy binary, and loads
	# libRack/resources from Contents/Resources only in the helper process.
	add_custom_command(TARGET RackVST3Isolated POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E make_directory "${RACK_VST3_ISOLATED_MACOS_DIR}"
		COMMAND ${CMAKE_COMMAND} -E make_directory "${RACK_VST3_ISOLATED_RESOURCES_DIR}"
		COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RACK_LIB}" "${RACK_VST3_ISOLATED_RESOURCES_DIR}/${RACK_VST3_LIB_NAME}"
		COMMAND ${CMAKE_COMMAND} -E copy_directory "${RACK_RESOURCES_DIR}/res" "${RACK_VST3_ISOLATED_RESOURCES_DIR}/res"
		COMMAND ${CMAKE_COMMAND} -E copy_directory "${RACK_RESOURCES_DIR}/translations" "${RACK_VST3_ISOLATED_RESOURCES_DIR}/translations"
		COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RACK_RESOURCES_DIR}/Core.json" "${RACK_VST3_ISOLATED_RESOURCES_DIR}/Core.json"
		COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RACK_RESOURCES_DIR}/template.vcv" "${RACK_VST3_ISOLATED_RESOURCES_DIR}/template.vcv"
		COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RACK_RESOURCES_DIR}/cacert.pem" "${RACK_VST3_ISOLATED_RESOURCES_DIR}/cacert.pem"
		COMMAND ${CMAKE_COMMAND} -E copy_if_different "${RACK_RESOURCES_DIR}/LICENSE-GPLv3.txt" "${RACK_VST3_ISOLATED_RESOURCES_DIR}/LICENSE-GPLv3.txt"
		COMMENT "Packaging process-isolated VST3 proxy and helper"
	)
	if(RACK_FUNDAMENTAL_PACKAGES)
		add_custom_command(TARGET RackVST3Isolated POST_BUILD
			COMMAND ${CMAKE_COMMAND} -E copy_if_different ${RACK_FUNDAMENTAL_PACKAGES} "${RACK_VST3_ISOLATED_RESOURCES_DIR}/"
			COMMENT "Copying Fundamental package into isolated VST3 bundle"
		)
	endif()
	add_custom_command(TARGET RackVST3Isolated POST_BUILD
		COMMENT "Finalizing isolated VST3 bundle"
	)
endif()

# Always keep the packaged helper binary in sync with rack-vst3-host, even
# when only host.cpp changed (RackVST3Isolated itself does not relink then).
if(APPLE)
	add_custom_target(RackVST3IsolatedPackage ALL
		COMMAND ${CMAKE_COMMAND} -E copy_if_different "$<TARGET_FILE:rack-vst3-host>" "${RACK_VST3_ISOLATED_MACOS_DIR}/rack-vst3-host"
		COMMAND install_name_tool -change libRack.dylib "@loader_path/../Resources/libRack.dylib" "${RACK_VST3_ISOLATED_MACOS_DIR}/rack-vst3-host"
		COMMAND codesign --force --deep --sign - "${RACK_VST3_ISOLATED_PACKAGE_PATH}"
		DEPENDS RackVST3Isolated rack-vst3-host
		COMMENT "Packaging rack-vst3-host into RackVST3Isolated.vst3"
	)
	add_dependencies(RackVST3IsolatedPackage RackVST3Isolated)
endif()

# Optional smoke-test host (not part of the default build).
if(APPLE)
	add_executable(RackVST3Smoke EXCLUDE_FROM_ALL
		tests/smoke_host.cpp
		"${VST3SDK_DIR}/public.sdk/source/vst/hosting/module_mac.mm"
		"${VST3SDK_DIR}/public.sdk/source/common/memorystream.cpp"
	)
	set_source_files_properties("${VST3SDK_DIR}/public.sdk/source/vst/hosting/module_mac.mm"
		PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
	target_compile_features(RackVST3Smoke PRIVATE cxx_std_17)
	target_link_libraries(RackVST3Smoke PRIVATE sdk_hosting sdk "-framework Cocoa" "-framework CoreFoundation")

	add_executable(RackVST3EditorSmoke EXCLUDE_FROM_ALL
		tests/editor_smoke.mm
		"${VST3SDK_DIR}/public.sdk/source/vst/hosting/module_mac.mm"
		"${VST3SDK_DIR}/public.sdk/source/common/memorystream.cpp"
	)
	set_source_files_properties(
		tests/editor_smoke.mm
		"${VST3SDK_DIR}/public.sdk/source/vst/hosting/module_mac.mm"
		PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
	target_compile_features(RackVST3EditorSmoke PRIVATE cxx_std_17)
	target_link_libraries(RackVST3EditorSmoke PRIVATE sdk_hosting sdk "-framework Cocoa" "-framework CoreFoundation" "-framework OpenGL")

	# Multi-instance stress smoke: 3 components, two attached editors,
	# interleaved audio/MIDI/automation, concurrent state calls and MCP.
	add_executable(RackVST3MultiSmoke EXCLUDE_FROM_ALL
		tests/multi_smoke.mm
		"${VST3SDK_DIR}/public.sdk/source/vst/hosting/module_mac.mm"
		"${VST3SDK_DIR}/public.sdk/source/common/memorystream.cpp"
	)
	set_source_files_properties(
		tests/multi_smoke.mm
		"${VST3SDK_DIR}/public.sdk/source/vst/hosting/module_mac.mm"
		PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
	target_compile_features(RackVST3MultiSmoke PRIVATE cxx_std_17)
	target_link_libraries(RackVST3MultiSmoke PRIVATE sdk_hosting sdk
		"-framework Cocoa" "-framework CoreFoundation" "-framework OpenGL")

	# MI-14 process-isolation smoke: proxy bundle + per-instance helper
	# processes, crash/restart recovery, no libRack mapped in the DAW process.
	add_executable(RackVST3ProcessSmoke EXCLUDE_FROM_ALL
		tests/process_smoke.mm
		"${VST3SDK_DIR}/public.sdk/source/vst/hosting/module_mac.mm"
		"${VST3SDK_DIR}/public.sdk/source/common/memorystream.cpp"
		"${CMAKE_CURRENT_SOURCE_DIR}/src/ipc.cpp"
	)
	set_source_files_properties(
		tests/process_smoke.mm
		"${VST3SDK_DIR}/public.sdk/source/vst/hosting/module_mac.mm"
		PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
	target_compile_features(RackVST3ProcessSmoke PRIVATE cxx_std_17)
	target_include_directories(RackVST3ProcessSmoke PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
	target_link_libraries(RackVST3ProcessSmoke PRIVATE sdk_hosting sdk
		"-framework Cocoa" "-framework CoreFoundation" "-framework OpenGL")
	add_dependencies(RackVST3ProcessSmoke RackVST3IsolatedPackage)

	# ABI/state round-trip fixture: stable VST3 UIDs/parameter contract and
	# RKV3 v1/v2/v3 compatibility, view-state round-trip and corrupt-state
	# rejection.
	add_executable(RackVST3StateFixture EXCLUDE_FROM_ALL
		tests/state_fixture.cpp
		"${VST3SDK_DIR}/public.sdk/source/vst/hosting/module_mac.mm"
		"${VST3SDK_DIR}/public.sdk/source/common/memorystream.cpp"
	)
	set_source_files_properties("${VST3SDK_DIR}/public.sdk/source/vst/hosting/module_mac.mm"
		PROPERTIES COMPILE_OPTIONS "-fobjc-arc")
	target_compile_features(RackVST3StateFixture PRIVATE cxx_std_17)
	target_link_libraries(RackVST3StateFixture PRIVATE sdk_hosting sdk
		"-framework Cocoa" "-framework CoreFoundation")
endif()
