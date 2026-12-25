# DLSS Ray Reconstruction for the standalone host. Optional, NVIDIA's license doesn't allow shipping the SDK with GPL source.
if(DEFINED ENV{NGX_SDK_DIR})
    set(NGX_SDK_DIR "$ENV{NGX_SDK_DIR}" CACHE PATH "NGX (DLSS) SDK folder (from env:NGX_SDK_DIR)" FORCE)
endif()
set(NGX_SDK_DIR "" CACHE PATH "NGX (DLSS) SDK folder, empty builds without DLSS Ray Reconstruction")
set(NGX_DLSSD_DLL "" CACHE FILEPATH "nvngx_dlssd.dll to install, empty looks for it in NGX_SDK_DIR")

if(NOT NGX_SDK_DIR)
    message(STATUS "NGX_SDK_DIR is not set, building without DLSS Ray Reconstruction")
    return()
endif()

if(NOT EXISTS "${NGX_SDK_DIR}/include/nvsdk_ngx_helpers_dlssd_d3d.h")
    message(FATAL_ERROR "NGX_SDK_DIR (${NGX_SDK_DIR}) has no include/nvsdk_ngx_helpers_dlssd_d3d.h")
endif()

# NVIDIA's DLSS repository has an x64 folder, next to older toolsets and ARM. Streamline's copy doesn't.
set(NGX_LIBRARY_DIR "${NGX_SDK_DIR}/lib/Windows_x86_64")
if(EXISTS "${NGX_LIBRARY_DIR}/x64/nvsdk_ngx_d.lib")
    set(NGX_LIBRARY_DIR "${NGX_LIBRARY_DIR}/x64")
endif()
# _d is the dynamic CRT
set(NGX_LIBRARY "${NGX_LIBRARY_DIR}/nvsdk_ngx_d.lib")
set(NGX_LIBRARY_DEBUG "${NGX_LIBRARY_DIR}/nvsdk_ngx_d_dbg.lib")
if(NOT EXISTS "${NGX_LIBRARY}" OR NOT EXISTS "${NGX_LIBRARY_DEBUG}")
    message(FATAL_ERROR "nvsdk_ngx_d.lib or nvsdk_ngx_d_dbg.lib not found in ${NGX_LIBRARY_DIR}")
endif()

target_include_directories(${PROJECT_NAME} SYSTEM PRIVATE "${NGX_SDK_DIR}/include")
target_compile_definitions(${PROJECT_NAME} PRIVATE CERT_NGX)
target_link_libraries(${PROJECT_NAME} PRIVATE "$<IF:$<CONFIG:Debug>,${NGX_LIBRARY_DEBUG},${NGX_LIBRARY}>")

set(NGX_DLSSD_DLL_FOUND "${NGX_DLSSD_DLL}")
if(NOT NGX_DLSSD_DLL_FOUND)
    # The one in dev shows a watermark
    set(NGX_DLSSD_DLL_FOUND "${NGX_SDK_DIR}/lib/Windows_x86_64/rel/nvngx_dlssd.dll")
endif()

if(EXISTS "${NGX_DLSSD_DLL_FOUND}")
    install(FILES "${NGX_DLSSD_DLL_FOUND}" DESTINATION ${PLUGIN_INSTALL_DIR} COMPONENT Mod)
    file(GLOB NGX_LICENSE "${NGX_SDK_DIR}/license.txt" "${NGX_SDK_DIR}/LICENSE.txt")
    if(NGX_LICENSE)
        list(GET NGX_LICENSE 0 NGX_LICENSE)
        install(FILES "${NGX_LICENSE}" DESTINATION ${PLUGIN_INSTALL_DIR} RENAME nvngx_dlssd.license.txt COMPONENT Mod)
    endif()
else()
    message(WARNING "nvngx_dlssd.dll not found, DLSS Ray Reconstruction needs it next to the plugin. Set NGX_DLSSD_DLL to install it.")
endif()
