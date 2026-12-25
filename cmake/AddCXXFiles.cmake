function(add_cxx_files TARGET)
	file(GLOB_RECURSE INCLUDE_FILES
		LIST_DIRECTORIES false
		CONFIGURE_DEPENDS
		"include/*.h"
		"include/*.hpp"
		"include/*.hxx"
		"include/*.inl"
	)

	source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR}/include
		PREFIX "Header Files"
		FILES ${INCLUDE_FILES})


	file(GLOB_RECURSE INTEROP_FILES
		LIST_DIRECTORIES false
		CONFIGURE_DEPENDS
		"interop/**/*.h"
		"interop/**/*.hlsli"
	)

	source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR}/interop
		PREFIX "Interop Files"
		FILES ${INTEROP_FILES})

	target_sources("${TARGET}" PUBLIC ${INCLUDE_FILES} ${INTEROP_FILES})

	file(GLOB_RECURSE HEADER_FILES
		LIST_DIRECTORIES false
		CONFIGURE_DEPENDS
		"src/*.h"
		"src/*.hpp"
		"src/*.hxx"
		"src/*.inl"
	)

	source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR}/src
		PREFIX "Header Files"
		FILES ${HEADER_FILES})

	target_sources("${TARGET}" PRIVATE ${HEADER_FILES})

	file(GLOB_RECURSE SOURCE_FILES
		LIST_DIRECTORIES false
		CONFIGURE_DEPENDS
		"src/*.cpp"
		"src/*.cxx"
	)

	if(BUILD_FALLOUT4)
		list(FILTER SOURCE_FILES EXCLUDE REGEX ".*/src/Core/Skyrim/.*")
		list(FILTER SOURCE_FILES EXCLUDE REGEX ".*/src/Core/Material/Skyrim/.*")
		list(FILTER HEADER_FILES EXCLUDE REGEX ".*/src/Core/Skyrim/.*")
		list(FILTER HEADER_FILES EXCLUDE REGEX ".*/src/Core/Material/Skyrim/.*")
		list(FILTER SOURCE_FILES EXCLUDE REGEX ".*/src/Standalone/Skyrim/.*")
		list(FILTER HEADER_FILES EXCLUDE REGEX ".*/src/Standalone/Skyrim/.*")
	elseif(BUILD_SKYRIM)
		list(FILTER SOURCE_FILES EXCLUDE REGEX ".*/src/Core/Fallout4/.*")
		list(FILTER SOURCE_FILES EXCLUDE REGEX ".*/src/Core/Material/Fallout4/.*")
		list(FILTER HEADER_FILES EXCLUDE REGEX ".*/src/Core/Fallout4/.*")
		list(FILTER HEADER_FILES EXCLUDE REGEX ".*/src/Core/Material/Fallout4/.*")
		list(FILTER SOURCE_FILES EXCLUDE REGEX ".*/src/Standalone/Fallout4/.*")
		list(FILTER HEADER_FILES EXCLUDE REGEX ".*/src/Standalone/Fallout4/.*")
	endif()

	source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR}/src
		PREFIX "Source Files"
		FILES ${SOURCE_FILES})

	target_sources("${TARGET}" PRIVATE ${SOURCE_FILES})

	file(GLOB_RECURSE HLSL_FILES
		LIST_DIRECTORIES false
		CONFIGURE_DEPENDS
		"shaders/**/*.hlsl"
		"shaders/**/*.hlsli"
		"interop/**/*.hlsl"
		"interop/**/*.hlsli"
	)

	set(HLSL_FILES ${HLSL_FILES} PARENT_SCOPE)

	list(APPEND CPP_SOURCES ${HEADER_FILES})
	list(APPEND CPP_SOURCES ${SOURCE_FILES})
	set(CPP_SOURCES ${CPP_SOURCES} PARENT_SCOPE)

	source_group(TREE ${CMAKE_CURRENT_SOURCE_DIR}/
		PREFIX "HLSL Files"
		FILES ${HLSL_FILES})

	set_source_files_properties(${HLSL_FILES} PROPERTIES VS_TOOL_OVERRIDE "None")

	target_sources("${TARGET}" PRIVATE ${HLSL_FILES})
endfunction()
