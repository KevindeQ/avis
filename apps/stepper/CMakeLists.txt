# The headless stepper (docs/design/13-build-and-quality.md §6, docs/tasks/21-stepper-and-milestone-1.md §21.1): the
# Workbench's side of the protocol without UI or rendering. It links the Workbench's simulation library, so what it
# tests is what the Workbench runs.

add_library(AVIS_STEPPER_COMPONENTS OBJECT
	command_line.cpp
	command_line.h
	record_hashes.cpp
	record_hashes.h
	record_timings.cpp
	record_timings.h
	stepper_configuration.cpp
	stepper_configuration.h
	stepper_run.cpp
	stepper_run.h
	stepper_session.cpp
	stepper_session.h)

target_compile_features(AVIS_STEPPER_COMPONENTS PUBLIC cxx_std_${AVIS_REQUIRED_CXX_STANDARD})
set_target_properties(AVIS_STEPPER_COMPONENTS
	PROPERTIES
		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF
		AUTOMOC OFF)
target_include_directories(AVIS_STEPPER_COMPONENTS PUBLIC "${AVIS_SRC_DIR}/apps")
target_link_libraries(AVIS_STEPPER_COMPONENTS
	PUBLIC
		AVIS_APPLICATION
		AVIS_LIB
		AVIS_WORKBENCH_SIMULATION
		AVIS_YAML_READING
		yaml-cpp::yaml-cpp)

# The executable lives in its own directory, <bin>/stepper/, with its configuration and logs
set(AVIS_STEPPER_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/stepper")

add_executable(AVIS_STEPPER main.cpp)
target_compile_features(AVIS_STEPPER PUBLIC cxx_std_${AVIS_REQUIRED_CXX_STANDARD})
set_target_properties(AVIS_STEPPER
	PROPERTIES
		OUTPUT_NAME "avis_stepper"
		RUNTIME_OUTPUT_DIRECTORY "${AVIS_STEPPER_OUTPUT_DIRECTORY}"
		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF
		AUTOMOC OFF)
target_link_libraries(AVIS_STEPPER PRIVATE AVIS_STEPPER_COMPONENTS)
avis_deploy_runtime_dependencies(AVIS_STEPPER)
