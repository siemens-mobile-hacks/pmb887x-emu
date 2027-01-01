cmake_minimum_required(VERSION 3.16)

project(pmb887x-emu C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_EXPORT_COMPILE_COMMANDS TRUE)

include(ExternalProject)
include(CheckIPOSupported)
include(CTest)
include(GNUInstallDirs)

execute_process(
	COMMAND git describe --tags --dirty
	WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
	OUTPUT_VARIABLE PROJECT_VERSION
	OUTPUT_STRIP_TRAILING_WHITESPACE
)

configure_file("src/config.h.in" "config.h" @ONLY)

add_subdirectory(third_party/argparse)

if (BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
	set(CATCH_INSTALL_DOCS OFF CACHE BOOL "" FORCE)
	set(CATCH_INSTALL_EXTRAS OFF CACHE BOOL "" FORCE)
	add_subdirectory(third_party/catch2 EXCLUDE_FROM_ALL)
	set(SIEMENSFW_BUILD_TESTS ON)
endif()

add_subdirectory(src/siemens)

add_library(
	ptr89 STATIC
	third_party/ptr89/lib/src/Arch.cpp
	third_party/ptr89/lib/src/Parser.cpp
	third_party/ptr89/lib/src/Pattern.cpp
	third_party/ptr89/lib/src/Tokenizer.cpp
	third_party/ptr89/lib/src/utils.cpp
)
target_include_directories(ptr89 PUBLIC "${CMAKE_SOURCE_DIR}/third_party/ptr89/lib")
target_link_libraries(ptr89 PUBLIC siemensfw-dependencies)
target_compile_features(ptr89 PUBLIC cxx_std_20)

add_executable(
	emu
	src/board_config.cpp
	src/main.cpp
	src/qemu_args.cpp
	src/utils/file.cpp
	src/utils/process.cpp
	src/utils/string.cpp
	src/utils/temp_file.cpp
)
set_target_properties(emu PROPERTIES OUTPUT_NAME "pmb887x-emu")
target_include_directories(emu PRIVATE "${CMAKE_BINARY_DIR}" "${CMAKE_SOURCE_DIR}/src")
install(TARGETS emu RUNTIME DESTINATION bin)

if (BUILD_STATIC)
	target_link_options(emu PUBLIC -static -static-libgcc -static-libstdc++)
endif()

if (CMAKE_BUILD_TYPE MATCHES "Release")
	check_ipo_supported(RESULT HAVE_IPO)
	if (HAVE_IPO)
		set_property(TARGET emu siemensfw PROPERTY INTERPROCEDURAL_OPTIMIZATION TRUE)
	endif()
	target_link_options(emu PUBLIC -s)
endif()

target_link_libraries(emu PUBLIC argparse SiemensFW::SiemensFW siemensfw-dependencies ptr89)
target_compile_options(emu PUBLIC -Wall -Wextra -Werror -O3)

if (BUILD_TESTING AND NOT CMAKE_CROSSCOMPILING)
	add_subdirectory(tests)
endif()

execute_process(COMMAND nproc OUTPUT_VARIABLE BUILD_THREADS)
string(REGEX REPLACE "\n$" "" BUILD_THREADS "${BUILD_THREADS}")

if (CMAKE_SYSTEM_NAME STREQUAL "Windows")
	set(MINGW_CROSS_PREFIX "${CMAKE_SYSTEM_PROCESSOR}-w64-mingw32-" CACHE STRING "Cross toolchain prefix for QEMU")
	set(MINGW_DLL_DIR "" CACHE PATH "Directory with the runtime DLLs to bundle")
	if (NOT MINGW_DLL_DIR)
		message(FATAL_ERROR "MINGW_DLL_DIR is not set")
	endif()

	target_link_options(emu PUBLIC -static -static-libgcc -static-libstdc++)

	SET(QEMU_CONFIGURE_OPTIONS
		--prefix=${CMAKE_BINARY_DIR}/dist/qemu
		--cross-prefix=${MINGW_CROSS_PREFIX}
		--disable-werror
		--disable-user
		--target-list=arm-softmmu,c166-softmmu
		--disable-docs
		--disable-install-blobs
		--disable-tests
		--without-default-features
		-Dbuildtype=release
		--disable-qom-cast-debug
		--enable-trace-backends=nop
		--enable-hmp
		--enable-gtk
		--enable-pixman
		--enable-png
		--enable-amrnb
		--enable-faad2
		--enable-mpg123
		--enable-gstreamer
		--enable-iconv
		--enable-opengl
		--enable-dsound
		--enable-sdl
		--enable-tcg
		--enable-slirp
		--enable-vvfat
		--enable-qcow1
		--enable-lto
		--enable-strip
	)

	set(DIST_DIR "${CMAKE_BINARY_DIR}/dist")
	add_custom_command(TARGET emu POST_BUILD COMMAND ${CMAKE_COMMAND} -E make_directory "${DIST_DIR}")
	add_custom_command(TARGET emu POST_BUILD COMMAND ${CMAKE_COMMAND} -E make_directory "${DIST_DIR}/qemu")
	add_custom_command(TARGET emu POST_BUILD COMMAND ${CMAKE_COMMAND} -E make_directory "${DIST_DIR}/boards")
	add_custom_command(TARGET emu POST_BUILD COMMAND ${CMAKE_COMMAND} -E make_directory "${DIST_DIR}/boards/include")
	add_custom_command(TARGET emu POST_BUILD COMMAND ${CMAKE_COMMAND} -E make_directory "${DIST_DIR}/boards/include/mixins")

	# Copy executables
	add_custom_command(TARGET emu POST_BUILD
		COMMAND ${CMAKE_COMMAND} -E copy_if_different "${CMAKE_BINARY_DIR}/pmb887x-emu.exe" "${DIST_DIR}/pmb887x-emu.exe"
		VERBATIM
	)

	# Copy DLL's
	file(GLOB SYSROOT_DLLS "${MINGW_DLL_DIR}/*.dll")
	foreach(dll_file IN LISTS SYSROOT_DLLS)
		add_custom_command(TARGET emu POST_BUILD
			COMMAND ${CMAKE_COMMAND} -E copy_if_different "${dll_file}" "${DIST_DIR}/qemu"
			VERBATIM
		)
	endforeach()

	# GStreamer finds its plugins in ../lib/gstreamer-1.0 next to the directory of its DLL
	file(GLOB GSTREAMER_PLUGINS "${MINGW_DLL_DIR}/../lib/gstreamer-1.0/*.dll")
	add_custom_command(TARGET emu POST_BUILD COMMAND ${CMAKE_COMMAND} -E make_directory "${DIST_DIR}/lib/gstreamer-1.0")
	foreach(plugin_file IN LISTS GSTREAMER_PLUGINS)
		add_custom_command(TARGET emu POST_BUILD
			COMMAND ${CMAKE_COMMAND} -E copy_if_different "${plugin_file}" "${DIST_DIR}/lib/gstreamer-1.0"
			VERBATIM
		)
	endforeach()

	# Copy boards
	foreach(board_dir IN ITEMS "" "include/" "include/mixins/")
		file(GLOB BOARDS_LIST "${CMAKE_SOURCE_DIR}/hwdb/board/${board_dir}*.toml")
		foreach(board_file IN LISTS BOARDS_LIST)
			add_custom_command(TARGET emu POST_BUILD
				COMMAND ${CMAKE_COMMAND} -E copy_if_different "${board_file}" "${DIST_DIR}/boards/${board_dir}"
				VERBATIM
			)
		endforeach()
	endforeach()

	ExternalProject_Add(qemu
		PREFIX ${CMAKE_BINARY_DIR}/dist/qemu
		SOURCE_DIR ${CMAKE_SOURCE_DIR}/qemu
		BINARY_DIR ${CMAKE_BINARY_DIR}/qemu-build
		INSTALL_DIR ${CMAKE_BINARY_DIR}/dist/qemu

		CONFIGURE_COMMAND ${CMAKE_SOURCE_DIR}/qemu/configure ${QEMU_CONFIGURE_OPTIONS}
		BUILD_COMMAND $(MAKE)
		INSTALL_COMMAND $(MAKE) install

		BUILD_ALWAYS TRUE
	)
else()
	SET(QEMU_CONFIGURE_OPTIONS
		--prefix=${CMAKE_BINARY_DIR}/qemu-install
		--target-list=arm-softmmu,c166-softmmu
		--disable-werror
		--disable-docs
		--disable-install-blobs
		--disable-tests
		--without-default-features
		-Dbuildtype=release
		--disable-qom-cast-debug
		--enable-trace-backends=nop
		--enable-hmp
		--enable-lto
		--enable-gettext
		--enable-iconv
		--enable-pixman
		--enable-png
		--enable-amrnb
		--enable-faad2
		--enable-mpg123
		--enable-gstreamer
		--enable-tcg
		--enable-capstone
		--enable-slirp
		--enable-vvfat
		--enable-qcow1
	)

	if (CMAKE_SYSTEM_NAME STREQUAL "Darwin")
		SET(QEMU_CONFIGURE_OPTIONS
			${QEMU_CONFIGURE_OPTIONS}
			--enable-cocoa
			--enable-coreaudio
		)
	else()
		SET(QEMU_CONFIGURE_OPTIONS
			${QEMU_CONFIGURE_OPTIONS}
			--enable-smartcard
			--enable-gtk
			--enable-iconv
			--enable-libudev
			--enable-linux-aio
			--enable-linux-io-uring
			--enable-pa
			--enable-xkbcommon
			--enable-multiprocess
			--enable-malloc-trim
		)
	endif()

	if (CMAKE_BUILD_TYPE STREQUAL "Release")
		SET(QEMU_CONFIGURE_OPTIONS ${QEMU_CONFIGURE_OPTIONS} --enable-strip)
	endif()

	if (BUILD_STATIC)
		SET(QEMU_CONFIGURE_OPTIONS ${QEMU_CONFIGURE_OPTIONS} --static)
	endif()

	install(
		DIRECTORY ${CMAKE_SOURCE_DIR}/hwdb/board/
		DESTINATION share/pmb887x-emu/boards
		FILES_MATCHING PATTERN "*.toml"
	)

	install(
		DIRECTORY ${CMAKE_BINARY_DIR}/qemu-install/
		DESTINATION share/pmb887x-emu/qemu
		USE_SOURCE_PERMISSIONS
	)

	ExternalProject_Add(qemu
		PREFIX ${CMAKE_BINARY_DIR}/qemu-prefix
		SOURCE_DIR ${CMAKE_SOURCE_DIR}/qemu
		BINARY_DIR ${CMAKE_BINARY_DIR}/qemu-build
		INSTALL_DIR ${CMAKE_BINARY_DIR}/qemu-install

		CONFIGURE_COMMAND ${CMAKE_SOURCE_DIR}/qemu/configure ${QEMU_CONFIGURE_OPTIONS}
		BUILD_COMMAND $(MAKE)
		INSTALL_COMMAND ${CMAKE_COMMAND} -E env --unset=DESTDIR $(MAKE) install > /dev/null

		BUILD_ALWAYS TRUE
	)
endif()

if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
	string(REGEX REPLACE "^v" "" DEB_VERSION "${PROJECT_VERSION}")
	string(REPLACE "-" "+" DEB_VERSION "${DEB_VERSION}")

	set(CPACK_GENERATOR DEB)
	set(CPACK_PACKAGE_NAME pmb887x-emu)
	set(CPACK_PACKAGE_VERSION "${DEB_VERSION}")
	set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Infineon PMB887x-based phones emulator")
	set(CPACK_DEBIAN_PACKAGE_MAINTAINER "siemens-mobile-hacks")
	set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "https://github.com/siemens-mobile-hacks/pmb887x-emu")
	set(CPACK_DEBIAN_PACKAGE_SECTION otherosfs)
	set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
	set(CPACK_DEBIAN_PACKAGE_DEPENDS "gstreamer1.0-plugins-base")
	set(CPACK_DEBIAN_PACKAGE_RECOMMENDS "gstreamer1.0-plugins-good, gstreamer1.0-plugins-bad, gstreamer1.0-libav")
	set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
	include(CPack)
endif()
