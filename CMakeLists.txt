cmake_minimum_required(VERSION 3.21)
cmake_policy(SET CMP0116 NEW)
set(CMAKE_POLICY_WARNING_CMP0116 OFF)

project(
    CreationEngineRaytracing
    VERSION 0.1.1
    LANGUAGES CXX
)

# Make INSTALL depend on ALL build targets (default, but force it explicitly)
set(CMAKE_SKIP_INSTALL_ALL_DEPENDENCY OFF CACHE BOOL "" FORCE)

list(APPEND CMAKE_MODULE_PATH "${PROJECT_SOURCE_DIR}/cmake")

# Cached so build-triggered re-configures (which lack the preset environment) keep it.
if(DEFINED ENV{DEPLOY_DIR})
    set(DEPLOY_DIR "$ENV{DEPLOY_DIR}" CACHE PATH "Mod deploy folder (from env:DEPLOY_DIR)" FORCE)
endif()

# ########################################################################################################################
# ## Build options
# ########################################################################################################################
message("Options:")

option(
    AUTO_DEPLOYMENT
    "Copy the build output and addons to env:DEPLOY_DIR"
    OFF
)

option(
    NVRHI_WITH_NVAPI
    "Builds NVRHI with NVAPI for runtime shader profiling"
    OFF
)

if (NVRHI_WITH_NVAPI)
    add_compile_definitions(NVAPI)
endif()

# #######################################################################################################################
# # Add CMake features
# #######################################################################################################################
include(XSEPlugin)

# #######################################################################################################################
# # Find dependencies
# #######################################################################################################################
find_path(BSHOSHANY_THREAD_POOL_INCLUDE_DIRS "BS_thread_pool.hpp")
find_package(magic_enum CONFIG REQUIRED)
find_package(xbyak CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(EASTL CONFIG REQUIRED)
find_package(directxtk CONFIG REQUIRED)
find_path(CLIB_UTIL_INCLUDE_DIRS "ClibUtil/utils.hpp")
find_package(cppwinrt CONFIG REQUIRED)
find_package(directx-dxc CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(mikktspace CONFIG REQUIRED)
find_package(unordered_dense CONFIG REQUIRED)

include(detours)

target_link_libraries(
	${PROJECT_NAME}
	PRIVATE
	Microsoft::DirectXTK
	Microsoft::DirectX-Headers
    EASTL
	unordered_dense::unordered_dense
	d3d12.lib
	magic_enum::magic_enum
    xbyak::xbyak
    mikktspace::mikktspace
	d3dcompiler.lib
	${DETOURS_LIBRARIES}
)

if(BUILD_FALLOUT4)
    target_link_libraries(
	    ${PROJECT_NAME}
	    PRIVATE
        spdlog::spdlog
	    bcrypt.lib
	    d3d11.lib
	    dxgi.lib
	    version.lib
	    ws2_32.lib
	    dbghelp.lib
    )
endif()

# Some third-party libs (e.g. nvrhi with dx12) are built with /GL.
# In RelWithDebInfo, align linker options to avoid LNK4075/LNK1218 when warnings are treated as errors.
if(MSVC)
    target_link_options(
        ${PROJECT_NAME}
        PRIVATE
            "$<$<CONFIG:RelWithDebInfo>:/LTCG>"
            "$<$<CONFIG:RelWithDebInfo>:/INCREMENTAL:NO>"
    )
endif()

include(NVRHI)

include(NRD)

# RTXDI library (ReSTIR DI / GI / PT)
include(RTXDI)

target_compile_definitions(
    ${PROJECT_NAME}
    PRIVATE 
    CERT_EXPORTS
    PLUGIN_FOLDER_W=L\"Data/${ScriptExtenderName}/Plugins\"
    PLUGIN_FOLDER=\"Data/${ScriptExtenderName}/Plugins\"
)

if(AUTO_DEPLOYMENT)
    if(NOT DEFINED DEPLOY_DIR OR DEPLOY_DIR STREQUAL "")
        message(FATAL_ERROR "AUTO_DEPLOYMENT is enabled but DEPLOY_DIR is not set. Please set the DEPLOY_DIR environment variable or use a preset that defines it.")
    endif()

    message(STATUS "Auto deployment enabled. Build output and addons will be copied to ${DEPLOY_DIR}")

    # Plain `cmake --install` deploys to DEPLOY_DIR; `--prefix <dir>` stages elsewhere (tools/release.ps1).
    set(CMAKE_INSTALL_PREFIX "${DEPLOY_DIR}" CACHE PATH "Install prefix" FORCE)
endif()

# Mod layout, relative to the install prefix. Component "Mod" lets packaging skip third-party install rules.
set(PLUGIN_INSTALL_DIR "${ScriptExtenderName}/Plugins")

include(NGX)

install(TARGETS ${PROJECT_NAME} RUNTIME DESTINATION ${PLUGIN_INSTALL_DIR} COMPONENT Mod)

install(FILES $<TARGET_PDB_FILE:${PROJECT_NAME}> DESTINATION ${PLUGIN_INSTALL_DIR} COMPONENT Mod OPTIONAL)

install(FILES $<TARGET_RUNTIME_DLLS:${PROJECT_NAME}> DESTINATION ${PLUGIN_INSTALL_DIR} COMPONENT Mod OPTIONAL)

install(FILES "$<TARGET_FILE_DIR:${PROJECT_NAME}>/GFSDK_Aftermath_Lib.x64.dll" DESTINATION ${PLUGIN_INSTALL_DIR} COMPONENT Mod OPTIONAL)

install(FILES "$<TARGET_FILE:Microsoft::DirectXShaderCompiler>" DESTINATION ${PLUGIN_INSTALL_DIR} COMPONENT Mod OPTIONAL)

file(GLOB_RECURSE D3D12_CORE_DLL "${CMAKE_BINARY_DIR}/vcpkg_installed/*/bin/D3D12Core.dll")
if(D3D12_CORE_DLL)
    list(GET D3D12_CORE_DLL 0 D3D12_CORE_DLL_FIRST)
    install(FILES ${D3D12_CORE_DLL_FIRST} DESTINATION ${PLUGIN_INSTALL_DIR} COMPONENT Mod)
endif()

file(GLOB_RECURSE D3D12_SDK_LAYERS "${CMAKE_BINARY_DIR}/vcpkg_installed/*/bin/d3d12SDKLayers.dll")
if(D3D12_SDK_LAYERS)
    list(GET D3D12_SDK_LAYERS 0 D3D12_SDK_LAYERS_FIRST)
    install(FILES ${D3D12_SDK_LAYERS_FIRST} DESTINATION ${PLUGIN_INSTALL_DIR} COMPONENT Mod)
endif()

install(DIRECTORY ${CMAKE_SOURCE_DIR}/shaders/ DESTINATION Shaders COMPONENT Mod)

install(DIRECTORY ${CMAKE_SOURCE_DIR}/interop/ DESTINATION Shaders/Interop COMPONENT Mod)

if(BUILD_SKYRIM)
    # Settings menu for standalone mode, generated by tools/skyrim_mcm.py
    install(DIRECTORY ${CMAKE_SOURCE_DIR}/package/Skyrim/ DESTINATION . COMPONENT Mod)
endif()

if(BUILD_FALLOUT4)
    # Ship an empty config so the settings are saved into the mod's own file.
    # Never replaces an existing one, it holds the user's settings.
    install(CODE "
        set(_config_dir \"\${CMAKE_INSTALL_PREFIX}/${PLUGIN_INSTALL_DIR}\")
        if(NOT EXISTS \"\${_config_dir}/CreationEngineRaytracing.json\")
            file(INSTALL \"${CMAKE_SOURCE_DIR}/package/Fallout4/F4SE/Plugins/CreationEngineRaytracing.json\" DESTINATION \"\${_config_dir}\")
        endif()
    " COMPONENT Mod)
endif()

option(BUILD_BENCHMARKS "Build microbenchmarks" ON)
if(BUILD_BENCHMARKS)
    add_subdirectory(benchmarks)
endif()
