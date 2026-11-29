# The World application (docs/design/05-world.md, docs/tasks/19-world.md): a headless console executable. Everything
# but main() is in AVIS_WORLD_COMPONENTS, an object library that the executable and AVIS_TESTS both link (13 §2.1.1),
# so the components are tested without the process. Sources include each other as "world/<file>.h" from apps/, so
# their names can't collide with the Workbench's.
add_library(AVIS_WORLD_COMPONENTS OBJECT
	actors.cpp
	actors.h
	command_line.cpp
	command_line.h
	composed_state.h
	contact_report.cpp
	contact_report.h
	contacts.cpp
	contacts.h
	crash_handler.cpp
	crash_handler.h
	geometry/bvh.cpp
	geometry/bvh.h
	geometry/ground_rule.cpp
	geometry/ground_rule.h
	geometry/ray_caster.cpp
	geometry/ray_caster.h
	geometry/two_level_bvh.cpp
	geometry/two_level_bvh.h
	host_channel.h
	host_coordinator.cpp
	host_coordinator.h
	run_executor.h
	run_loader.cpp
	run_loader.h
	routes.cpp
	routes.h
	scene_publisher.cpp
	scene_publisher.h
	scene_sink.h
	sensors/built_in_models.cpp
	sensors/built_in_models.h
	sensors/capture_schedule.cpp
	sensors/capture_schedule.h
	sensors/ideal_gnss_imu.cpp
	sensors/ideal_gnss_imu.h
	sensors/sensor_model.h
	sensors/sensor_model_registry.cpp
	sensors/sensor_model_registry.h
	sensors/sensor_producer.cpp
	sensors/sensor_producer.h
	step_executor.cpp
	step_executor.h
	step_wiring.h
	subscriptions.cpp
	subscriptions.h
	vehicle_registration.cpp
	vehicle_registration.h
	vehicle_report.cpp
	vehicle_report.h
	visibility.h
	work_queue.cpp
	work_queue.h
	world_catalogue.cpp
	world_catalogue.h
	world_configuration.cpp
	world_configuration.h
	world_root.cpp
	world_root.h
	world_service.cpp
	world_service.h
	world_store.cpp
	world_store.h
	zenoh_host_channel.cpp
	zenoh_host_channel.h
	zenoh_scene_sink.cpp
	zenoh_scene_sink.h)

target_compile_features(AVIS_WORLD_COMPONENTS PUBLIC cxx_std_${AVIS_REQUIRED_CXX_STANDARD})
set_target_properties(AVIS_WORLD_COMPONENTS
	PROPERTIES
		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF
		AUTOMOC OFF)
target_include_directories(AVIS_WORLD_COMPONENTS PUBLIC "${AVIS_SRC_DIR}/apps")
# describe's world_version (02 §5.2)
target_compile_definitions(AVIS_WORLD_COMPONENTS PRIVATE AVIS_WORLD_VERSION="${PACKAGE_VERSION}")
target_link_libraries(AVIS_WORLD_COMPONENTS
	PUBLIC
		AVIS_LIB
		AVIS_SHADER_LOADING
		AVIS_YAML_READING
		yaml-cpp::yaml-cpp
		# crash_handler.cpp: MiniDumpWriteDump
		dbghelp)

# The executable lives in its own directory, <bin>/world/, with its configuration, shaders and logs, apart from the
# Workbench's (12 §13 starts it from there)
set(AVIS_WORLD_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/world")

add_executable(AVIS_WORLD main.cpp)
target_compile_features(AVIS_WORLD PUBLIC cxx_std_${AVIS_REQUIRED_CXX_STANDARD})
set_target_properties(AVIS_WORLD
	PROPERTIES
		OUTPUT_NAME "avis_world"
		RUNTIME_OUTPUT_DIRECTORY "${AVIS_WORLD_OUTPUT_DIRECTORY}"
		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF
		AUTOMOC OFF)
target_link_libraries(AVIS_WORLD PRIVATE AVIS_WORLD_COMPONENTS)
avis_deploy_runtime_dependencies(AVIS_WORLD)

# The default configuration (05 §12): checked in as data/world.yaml and deployed next to the executable, the only place
# the World looks without --configuration. The World never writes it.
set(AVIS_WORLD_CONFIGURATION_SOURCE "${AVIS_SRC_DIR}/data/world.yaml")
set(AVIS_WORLD_CONFIGURATION_OUTPUT "${AVIS_WORLD_OUTPUT_DIRECTORY}/world.yaml")
add_custom_command(
	OUTPUT "${AVIS_WORLD_CONFIGURATION_OUTPUT}"
	COMMAND "${CMAKE_COMMAND}" -E copy_if_different
		"${AVIS_WORLD_CONFIGURATION_SOURCE}"
		"${AVIS_WORLD_CONFIGURATION_OUTPUT}"
	DEPENDS "${AVIS_WORLD_CONFIGURATION_SOURCE}"
	COMMENT "Deploying the default world.yaml"
	VERBATIM)
add_custom_target(AVIS_WORLD_CONFIGURATION DEPENDS "${AVIS_WORLD_CONFIGURATION_OUTPUT}")
add_dependencies(AVIS_WORLD AVIS_WORLD_CONFIGURATION)

# The World's shaders (the lidar's, task 19.12): data/shaders/world/ compiled into <bin>/world/data/shaders/world/ with
# their manifest.yaml, which world_root loads at startup (05 §12). They're built with the components, so the tests
# that create a world_root have them too. Until 19.12 writes the first shader there are none, and avis_add_shaders
# needs at least one: the directory then gets an empty manifest, so the startup load runs the same way.
set(AVIS_WORLD_SHADER_SOURCE_DIRECTORY "${AVIS_SRC_DIR}/data/shaders/world")
set(AVIS_WORLD_SHADER_OUTPUT_DIRECTORY "${AVIS_WORLD_OUTPUT_DIRECTORY}/data/shaders/world")
file(GLOB_RECURSE AVIS_WORLD_SHADERS CONFIGURE_DEPENDS "${AVIS_WORLD_SHADER_SOURCE_DIRECTORY}/*.hlsl")
list(FILTER AVIS_WORLD_SHADERS EXCLUDE REGEX "/include/")
list(SORT AVIS_WORLD_SHADERS)
if(AVIS_WORLD_SHADERS)
	avis_add_shaders(
		TARGET AVIS_WORLD_COMPONENTS
		SOURCES ${AVIS_WORLD_SHADERS}
		OUTPUT_DIRECTORY "${AVIS_WORLD_SHADER_OUTPUT_DIRECTORY}"
		INCLUDE_DIRECTORIES "${AVIS_WORLD_SHADER_SOURCE_DIRECTORY}/include")
else()
	file(GENERATE
		OUTPUT "${AVIS_WORLD_SHADER_OUTPUT_DIRECTORY}/manifest.yaml"
		CONTENT "# No World shaders yet (task 19.12 adds the lidar's): an empty library
avis_shader_manifest: 2
shaders: []
")
endif()

# For the tests, which create a world_root on the built shaders
set_property(TARGET AVIS_WORLD_COMPONENTS
	PROPERTY AVIS_SHADER_OUTPUT_DIRECTORY "${AVIS_WORLD_SHADER_OUTPUT_DIRECTORY}")
