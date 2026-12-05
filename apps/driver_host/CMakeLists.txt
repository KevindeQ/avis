# The Driver Host application (docs/design/05a-driver-host.md, docs/tasks/20-driver-host.md): a headless console
# executable. Everything but main() is in AVIS_DRIVER_HOST_COMPONENTS, an object library that the executable and
# AVIS_TESTS both link (13 §2.1.1), so the components are tested without the process. Models are directories under
# models/ whose sources are added here. Sources include each other as "driver_host/<file>.h" from apps/.
add_library(AVIS_DRIVER_HOST_COMPONENTS OBJECT
	belief_publisher.cpp
	belief_publisher.h
	command_line.cpp
	command_line.h
	driver_host_configuration.cpp
	driver_host_configuration.h
	driver_host_root.cpp
	driver_host_root.h
	fault_firewall.cpp
	fault_firewall.h
	fault_firewall_seh.cpp
	host_service.cpp
	host_service.h
	layer_drawing.cpp
	layer_drawing.h
	model/belief_writer.h
	model/context.h
	model/debug_draw.h
	model/event_sink.h
	model/model.h
	model/parameter_node.cpp
	model/parameter_node.h
	model/privileged_world.h
	model/registry.cpp
	model/registry.h
	model/request_error.h
	model/sensor_sample_view.h
	model/signal_sink.h
	model/types.cpp
	model/types.h
	model/world_services.h
	model_library/delayed.h
	model_library/ground_cache.cpp
	model_library/ground_cache.h
	model_library/kinematic_bicycle.cpp
	model_library/kinematic_bicycle.h
	model_library/pid.cpp
	model_library/pid.h
	model_library/pure_pursuit.cpp
	model_library/pure_pursuit.h
	model_library/route_follower.cpp
	model_library/route_follower.h
	models/example_constant_speed/example_constant_speed.cpp
	models/example_lane_follower/example_lane_follower.cpp
	models/recorded_trajectory/recorded_trajectory.cpp
	model_conversions.cpp
	model_conversions.h
	model_instance.cpp
	model_instance.h
	record_hashes.cpp
	record_hashes.h
	run_executor.h
	run_load.cpp
	run_load.h
	sample_decoding.cpp
	sample_decoding.h
	sample_receiver.cpp
	sample_receiver.h
	scene_stream.cpp
	scene_stream.h
	step_executor.cpp
	step_executor.h
	step_output.h
	tile_payload_cache.cpp
	tile_payload_cache.h
	watchdog.cpp
	watchdog.h
	world_connection.cpp
	world_connection.h
	zenoh_world_client.cpp
	zenoh_world_client.h)

target_compile_features(AVIS_DRIVER_HOST_COMPONENTS PUBLIC cxx_std_${AVIS_REQUIRED_CXX_STANDARD})
set_target_properties(AVIS_DRIVER_HOST_COMPONENTS
	PROPERTIES
		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF
		AUTOMOC OFF)
target_include_directories(AVIS_DRIVER_HOST_COMPONENTS PUBLIC "${AVIS_SRC_DIR}/apps")
# describe's host_version (02 §5.3)
target_compile_definitions(AVIS_DRIVER_HOST_COMPONENTS PRIVATE AVIS_DRIVER_HOST_VERSION="${PACKAGE_VERSION}")

# The Driver Host's test-only parts (docs/tasks/21-stepper-and-milestone-1.md §21.3, §21.4): driver_host.yaml's
# `testing` section (a deliberately slow observe, for the determinism tests) and the fault test models. Public, so the
# tests see which build they test.
option(AVIS_BUILD_TEST_MODELS "Build the Driver Host's test models and testing settings." ON)
if(AVIS_BUILD_TEST_MODELS)
	target_compile_definitions(AVIS_DRIVER_HOST_COMPONENTS PUBLIC AVIS_BUILD_TEST_MODELS)
	# The fault test models (test_throws, test_null_dereference, …) live with the tests but register in the host
	target_sources(AVIS_DRIVER_HOST_COMPONENTS
		PRIVATE
			"${AVIS_SRC_DIR}/tests/driver_host/test_models/fault_test_models.cpp"
			"${AVIS_SRC_DIR}/tests/driver_host/test_models/fault_test_models.h")
endif()
target_link_libraries(AVIS_DRIVER_HOST_COMPONENTS
	PUBLIC
		AVIS_APPLICATION
		AVIS_LIB
		AVIS_YAML_READING
		yaml-cpp::yaml-cpp

	# The cached tile payloads' checksums
	PRIVATE
		xxHash::xxhash)

# The executable lives in its own directory, <bin>/driver_host/, with its configuration and logs, apart from the
# Workbench's and the World's (12 §13 starts it from there)
set(AVIS_DRIVER_HOST_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/driver_host")

add_executable(AVIS_DRIVER_HOST main.cpp)
target_compile_features(AVIS_DRIVER_HOST PUBLIC cxx_std_${AVIS_REQUIRED_CXX_STANDARD})
set_target_properties(AVIS_DRIVER_HOST
	PROPERTIES
		OUTPUT_NAME "avis_driver_host"
		RUNTIME_OUTPUT_DIRECTORY "${AVIS_DRIVER_HOST_OUTPUT_DIRECTORY}"
		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF
		AUTOMOC OFF)
target_link_libraries(AVIS_DRIVER_HOST PRIVATE AVIS_DRIVER_HOST_COMPONENTS)
avis_deploy_runtime_dependencies(AVIS_DRIVER_HOST)

# The default configuration (05a §10): checked in as data/driver_host.yaml and deployed next to the executable, the only
# place the host looks without --configuration. The host never writes it.
set(AVIS_DRIVER_HOST_CONFIGURATION_SOURCE "${AVIS_SRC_DIR}/data/driver_host.yaml")
set(AVIS_DRIVER_HOST_CONFIGURATION_OUTPUT "${AVIS_DRIVER_HOST_OUTPUT_DIRECTORY}/driver_host.yaml")
add_custom_command(
	OUTPUT "${AVIS_DRIVER_HOST_CONFIGURATION_OUTPUT}"
	COMMAND "${CMAKE_COMMAND}" -E copy_if_different
		"${AVIS_DRIVER_HOST_CONFIGURATION_SOURCE}"
		"${AVIS_DRIVER_HOST_CONFIGURATION_OUTPUT}"
	DEPENDS "${AVIS_DRIVER_HOST_CONFIGURATION_SOURCE}"
	COMMENT "Deploying the default driver_host.yaml"
	VERBATIM)
add_custom_target(AVIS_DRIVER_HOST_CONFIGURATION DEPENDS "${AVIS_DRIVER_HOST_CONFIGURATION_OUTPUT}")
add_dependencies(AVIS_DRIVER_HOST AVIS_DRIVER_HOST_CONFIGURATION)
