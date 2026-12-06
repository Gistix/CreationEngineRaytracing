	set(XMAKE_MODE "releasedbg")

	set(CommonLibBuildPath "${CommonLibFullPath}/build/windows/x64/${XMAKE_MODE}")

	# Find xmake
	find_program(XMAKE_EXE 
		NAMES xmake xmake.exe
		HINTS "C:/Program Files/xmake/"
	)

	if(NOT XMAKE_EXE OR XMAKE_EXE STREQUAL "XMAKE_EXE-NOTFOUND")
		message(FATAL_ERROR "xmake.exe not found in PATH. Please install it or set XMAKE_EXE.")
	else()
		message(STATUS "Found xmake at: ${XMAKE_EXE}")
	endif()

	include(ExternalProject)

	if(DEFINED VCPKG_TARGET_TRIPLET AND NOT "${VCPKG_TARGET_TRIPLET}" STREQUAL "")
		set(_commonlibf4_vcpkg_triplet "${VCPKG_TARGET_TRIPLET}")
	else()
		set(_commonlibf4_vcpkg_triplet "x64-windows-static-md")
	endif()

	# Query xmake for the exact spdlog build CommonLibF4 linked against rather than globbing package caches.
	set(_commonlibf4_spdlog_sync "${CMAKE_CURRENT_BINARY_DIR}/sync_commonlibf4_spdlog.lua")
	file(WRITE "${_commonlibf4_spdlog_sync}" [=[
import("core.project.config")
import("core.project.project")

function main(vcpkg_prefix)
	config.load()
	local pkg = project.required_package("spdlog")
	assert(pkg and pkg:installdir(), "CommonLibF4 spdlog package not found in xmake config")
	local src = pkg:installdir()
	local inc_src = path.join(src, "include", "spdlog")
	local lib_src = path.join(src, "lib", "spdlog.lib")
	assert(os.isdir(inc_src) and os.isfile(lib_src), "Expected spdlog headers/lib missing in " .. src)
	os.mkdir(path.join(vcpkg_prefix, "include"))
	os.mkdir(path.join(vcpkg_prefix, "lib"))
	os.rm(path.join(vcpkg_prefix, "include", "spdlog"))
	os.cp(inc_src, path.join(vcpkg_prefix, "include"))
	os.cp(lib_src, path.join(vcpkg_prefix, "lib", "spdlog.lib"))
end
]=])

	ExternalProject_Add(
		CommonLibF4Build
		SOURCE_DIR ${CommonLibFullPath}
		CONFIGURE_COMMAND ${CMAKE_COMMAND} -E env
			XMAKE_COLORTERM=nocolor
			${XMAKE_EXE} f -P . -m ${XMAKE_MODE} -y
		BUILD_COMMAND ${CMAKE_COMMAND} -E env
			XMAKE_COLORTERM=nocolor
			${XMAKE_EXE} build -P . -y
		BUILD_IN_SOURCE 1
		INSTALL_COMMAND ${CMAKE_COMMAND} -E env
			XMAKE_COLORTERM=nocolor
			${XMAKE_EXE} l "${_commonlibf4_spdlog_sync}" "${CMAKE_BINARY_DIR}/vcpkg_installed/${_commonlibf4_vcpkg_triplet}"
	)

	add_library(${CommonLibTarget} STATIC IMPORTED GLOBAL)
	add_library(${CommonLibSharedTarget} STATIC IMPORTED GLOBAL)

	set_target_properties(${CommonLibName} PROPERTIES
		IMPORTED_LOCATION
			"${CommonLibBuildPath}/commonlibf4.lib"
		INTERFACE_INCLUDE_DIRECTORIES
			"${CommonLibFullPath}/include"
		INTERFACE_COMPILE_DEFINITIONS
			"COMMONLIB_RUNTIMECOUNT=3"
	)

	set_target_properties(${CommonLibSharedName} PROPERTIES
		IMPORTED_LOCATION
			"${CommonLibBuildPath}/commonlib-shared.lib"
		INTERFACE_INCLUDE_DIRECTORIES
			"${CommonLibSharedPath}/include"
	)

	add_dependencies(${CommonLibTarget} CommonLibF4Build)
	add_dependencies(${CommonLibSharedTarget} CommonLibF4Build)