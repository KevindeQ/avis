# The Workbench's simulation side (docs/design/12-workbench.md §2, §4, docs/tasks/12-workbench.md §12.1): the
# simulation thread and what it drives, as a Qt-free static library that AVIS_WORKBENCH and AVIS_TESTS link. The
# configuration it starts from is read by the Workbench target (configuration/).

add_library(AVIS_WORKBENCH_SIMULATION STATIC
	connection_thread.cpp
	demo_scene.cpp
	discovery.cpp
	lockstep_coordinator.cpp
	lockstep_run.cpp
	lockstep_status.cpp
	local_processes.cpp
	lockstep_watches.cpp
	open_run_provider.cpp
	remote_logs.cpp
	run_file_model.cpp
	run_history.cpp
	scene_applier.cpp
	scene_stream.cpp
	sensor_capture.cpp
	sensor_observer.cpp
	session_binding.cpp
	simulation_thread.cpp
	zenoh_endpoints.cpp)

target_compile_features(AVIS_WORKBENCH_SIMULATION
	PUBLIC cxx_std_${AVIS_REQUIRED_CXX_STANDARD})

set_target_properties(AVIS_WORKBENCH_SIMULATION
	PROPERTIES
		ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"

		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF

		# No Qt here: qt_standard_project_setup turns these on for every target
		AUTOMOC OFF
		AUTOUIC OFF
		AUTORCC OFF)

# Sources include "simulation/<file>.h" from apps/workbench/
target_include_directories(AVIS_WORKBENCH_SIMULATION
	PUBLIC
		"${CMAKE_CURRENT_SOURCE_DIR}/.."

	# AVIS_CHECK ("avis/detail/check.h") for the debug checks (docs/tasks/12-workbench.md, Conventions)
	PRIVATE
		"${AVIS_SRC_DIR}/lib")

target_link_libraries(AVIS_WORKBENCH_SIMULATION
	PUBLIC
		AVIS_LIB
		AVIS_WORKBENCH_RENDERING
		AVIS_WORKBENCH_REPRESENTATION)

# Defined by rendering/CMakeLists.txt: no Qt6:: target anywhere in the link dependencies
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _avis_check_no_qt_dependency AVIS_WORKBENCH_SIMULATION)
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _avis_check_no_yaml_dependency AVIS_WORKBENCH_SIMULATION)
