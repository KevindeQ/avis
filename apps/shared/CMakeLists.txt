# Small libraries shared by the applications (13 §2), never by AVIS_LIB: they link yaml-cpp, which the library keeps
# private. Includes read "yaml_reading/yaml_reading.h" and "shader_loading/shader_manifest_parser.h".

# Typed YAML reads with key paths and positions, for every application's own YAML readers (workbench.yaml, world.yaml,
# the shader manifest, the font atlas)
add_library(AVIS_YAML_READING STATIC
	yaml_reading/yaml_reading.cpp
	yaml_reading/yaml_reading.h)

# The shader manifest parser and the shader directory load (12 §10): the Workbench loads the renderer's shaders with
# them, the World its own
add_library(AVIS_SHADER_LOADING STATIC
	shader_loading/shader_directory_loading.cpp
	shader_loading/shader_directory_loading.h
	shader_loading/shader_manifest_parser.cpp
	shader_loading/shader_manifest_parser.h)

# What the headless applications' processes share (the World, the Driver Host): the command line, the configuration's
# common sections, the crash handler, the stop signal, and their services' queues
add_library(AVIS_APPLICATION STATIC
	application/command_line.cpp
	application/command_line.h
	application/configuration.cpp
	application/configuration.h
	application/crash_handler.cpp
	application/crash_handler.h
	application/diagnostics_publisher.cpp
	application/diagnostics_publisher.h
	application/executable.cpp
	application/executable.h
	application/hash_file.cpp
	application/hash_file.h
	application/service_support.h
	application/session_endpoints.h
	application/stop_signal.cpp
	application/stop_signal.h
	application/work_queue.cpp
	application/work_queue.h)

foreach(shared_library IN ITEMS AVIS_YAML_READING AVIS_SHADER_LOADING AVIS_APPLICATION)
	target_compile_features(${shared_library} PUBLIC cxx_std_${AVIS_REQUIRED_CXX_STANDARD})
	set_target_properties(${shared_library}
		PROPERTIES
			ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
			CXX_STANDARD_REQUIRED ON
			CXX_EXTENSIONS OFF
			AUTOMOC OFF)
	target_include_directories(${shared_library} PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
endforeach()

# yaml-cpp is public: yaml_reading.h includes it
target_link_libraries(AVIS_YAML_READING PUBLIC AVIS_LIB yaml-cpp::yaml-cpp)
target_link_libraries(AVIS_SHADER_LOADING PUBLIC AVIS_LIB PRIVATE AVIS_YAML_READING)
# dbghelp: crash_handler.cpp's MiniDumpWriteDump
target_link_libraries(AVIS_APPLICATION PUBLIC AVIS_LIB AVIS_YAML_READING PRIVATE dbghelp)
