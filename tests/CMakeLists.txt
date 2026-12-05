FetchContent_Declare(
  Catch2
  GIT_REPOSITORY https://github.com/catchorg/Catch2.git
  GIT_TAG        v3.4.0
)

FetchContent_MakeAvailable(Catch2)

add_executable(AVIS_TESTS)

# The Workbench's Qt-free libraries are tested here (docs/tasks/11-renderer.md §11.1, docs/tasks/12-workbench.md
# §12.1); they're defined with the apps
foreach(workbench_library IN ITEMS
		AVIS_WORKBENCH_RENDERING AVIS_WORKBENCH_REPRESENTATION AVIS_WORKBENCH_SIMULATION AVIS_WORLD_COMPONENTS
		AVIS_DRIVER_HOST_COMPONENTS AVIS_STEPPER_COMPONENTS)
	if(NOT TARGET ${workbench_library})
		message(FATAL_ERROR "The tests need the applications' libraries (${workbench_library}): configure with AVIS_INCLUDE_APPS=ON")
	endif()
endforeach()

target_compile_features(AVIS_TESTS
	PUBLIC cxx_std_${AVIS_REQUIRED_CXX_STANDARD})

set_target_properties(AVIS_TESTS
	PROPERTIES
		OUTPUT_NAME "avis_tests"

		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
		ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"

		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF)

target_link_libraries(AVIS_TESTS
	PRIVATE
		AVIS_LIB
		AVIS_WORKBENCH_RENDERING
		AVIS_WORKBENCH_REPRESENTATION
		AVIS_WORKBENCH_SIMULATION

		# The applications' shared libraries (apps/shared/), and the World's, the Driver Host's and the stepper's components
		AVIS_APPLICATION
		AVIS_DRIVER_HOST_COMPONENTS
		AVIS_SHADER_LOADING
		AVIS_STEPPER_COMPONENTS
		AVIS_WORLD_COMPONENTS
		AVIS_YAML_READING

		# Private dependencies of AVIS_LIB, linked directly: D3D12MemoryAllocator for the RHI white-box tests (they
		# include lib/avis/rhi/d3d12/ headers), the others for test_external_dependencies.cpp (zenoh-cpp through the
		# private glue header lib/avis/network/zenoh_glue.h)
		D3D12MemoryAllocator
		fastgltf::fastgltf
		xxHash::xxhash

		# test_geo_golden_vectors.cpp reads the golden vectors' JSON (fastgltf's simdjson, already vendored)
		simdjson::simdjson
		yaml-cpp::yaml-cpp
		zenohcxx::zenohc

		Catch2::Catch2WithMain)

# zenohc.dll next to avis_tests.exe
avis_deploy_runtime_dependencies(AVIS_TESTS)

# The local processes' stand-in (docs/tasks/12-workbench.md §12.27): the fake World or host as a process of its own,
# next to avis_tests.exe, which starts it
add_executable(AVIS_LOCAL_PROCESS_FAKE
	workbench/local_process_fake.cpp
	helpers/fake_host.cpp
	helpers/fake_support.cpp
	helpers/fake_world.cpp)
target_compile_features(AVIS_LOCAL_PROCESS_FAKE PUBLIC cxx_std_${AVIS_REQUIRED_CXX_STANDARD})
set_target_properties(AVIS_LOCAL_PROCESS_FAKE
	PROPERTIES
		OUTPUT_NAME "avis_local_process_fake"
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF)
target_link_libraries(AVIS_LOCAL_PROCESS_FAKE PRIVATE AVIS_LIB)
target_include_directories(AVIS_LOCAL_PROCESS_FAKE PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
add_dependencies(AVIS_TESTS AVIS_LOCAL_PROCESS_FAKE)

# White-box tests include private library headers (lib/avis/...), e.g. the IO operation registry. Tests in
# subdirectories (workbench/rendering/) include the helpers as "helpers/<file>.h" too.
target_include_directories(AVIS_TESTS
	PRIVATE
		${CMAKE_SOURCE_DIR}/lib
		${CMAKE_CURRENT_SOURCE_DIR})

# The Workbench's readers (command line, configuration, shader manifest, font atlas) are sources of the application
# (docs/design/12-workbench.md §2), compiled here too
get_property(AVIS_WORKBENCH_READER_SOURCES GLOBAL PROPERTY AVIS_WORKBENCH_READER_SOURCES)
target_sources(AVIS_TESTS PRIVATE ${AVIS_WORKBENCH_READER_SOURCES})

target_sources(AVIS_TESTS
	PRIVATE
		helpers/allocation_failure.cpp
		helpers/fake_host.cpp
		helpers/fake_support.cpp
		helpers/fake_world.cpp
		helpers/graphics_fixture.cpp
		helpers/renderer_fixture.cpp
		helpers/rhi_fixture.cpp
		test_any_sender_of.cpp
		test_application.cpp
		test_asio_senders_receivers.cpp
		test_async_file.cpp
		test_check.cpp
		test_enum_flags.cpp
		test_error.cpp
		test_external_dependencies.cpp
		test_file_operations.cpp
		test_finite_state_machine.cpp
		test_graphics_binding_layout.cpp
		test_graphics_error.cpp
		test_graphics_frame_scheduler.cpp
		test_graphics_gpu_completion_thread.cpp
		test_graphics_gpu_profiler.cpp
		test_graphics_linear_arena.cpp
		test_graphics_pipeline_cache.cpp
		test_graphics_public_headers.cpp
		test_graphics_readback_queue.cpp
		test_graphics_root_signature_registry.cpp
		test_graphics_shader_build.cpp
		test_graphics_shader_library.cpp
		test_graphics_shader_loading.cpp
		test_graphics_upload_queue.cpp
		test_helpers.cpp
		test_io_context.cpp
		test_io_error.cpp
		test_io_public_headers.cpp
		test_log.cpp
		test_mapped_file.cpp
		dataset/test_dataset_blobs.cpp
		dataset/test_dataset_boxes.cpp
		dataset/test_dataset_manifest.cpp
		dataset/test_dataset_pack_file.cpp
		driver_host/test_belief_publisher.cpp
		driver_host/test_driver_host_configuration.cpp
		driver_host/test_example_models.cpp
		driver_host/test_fault_firewall.cpp
		driver_host/test_fault_test_models.cpp
		driver_host/test_host_load.cpp
		driver_host/test_host_service.cpp
		driver_host/test_host_step_executor.cpp
		driver_host/model_testing/conformance.cpp
		driver_host/model_testing/conformance.h
		driver_host/model_testing/fake_world.cpp
		driver_host/model_testing/fake_world.h
		driver_host/model_testing/model_bench.cpp
		driver_host/model_testing/model_bench.h
		driver_host/model_testing/model_output.cpp
		driver_host/model_testing/model_output.h
		driver_host/model_testing/scripted_samples.cpp
		driver_host/model_testing/scripted_samples.h
		driver_host/test_model_conformance.cpp
		driver_host/test_model_headers.cpp
		driver_host/test_model_library.cpp
		driver_host/test_model_registry.cpp
		driver_host/test_model_testing.cpp
		driver_host/test_world_client.cpp
		geo/test_geo_cell_id.cpp
		geo/test_geo_frames.cpp
		geo/test_geo_golden_vectors.cpp
		network/test_network_error.cpp
		network/test_network_framing.cpp
		network/test_network_key_expressions.cpp
		network/test_network_public_headers.cpp
		network/test_network_publish_subscribe.cpp
		network/test_network_qoi.cpp
		network/test_network_query.cpp
		network/test_network_scout.cpp
		network/test_network_serializer.cpp
		network/test_network_session.cpp
		network/test_network_shared_memory.cpp
		network/test_protocol_host.cpp
		network/test_protocol_loopback.cpp
		network/test_protocol_scene_stream.cpp
		network/test_protocol_world.cpp
		network/test_protocol_world_host.cpp
		scene/test_gltf_avis_extensions.cpp
		simulation/test_example_run.cpp
		simulation/test_parameter_schema.cpp
		simulation/test_run_document.cpp
		simulation/test_run_file_hash.cpp
		simulation/test_run_files.cpp
		simulation/test_run_files_catalogue.cpp
		simulation/test_run_files_protocol.cpp
		simulation/test_run_files_validation.cpp
		simulation/test_run_files_yaml.cpp
		simulation/test_simulation_literals.cpp
		test_observables.cpp
		test_operation_registry.cpp
		test_parallel_backend.cpp
		test_render_graph_acceleration_structures.cpp
		test_render_graph_aliasing.cpp
		test_render_graph_barriers.cpp
		test_render_graph_build.cpp
		test_render_graph_compile.cpp
		test_render_graph_execute.cpp
		test_render_graph_frame.cpp
		test_rhi_command_lists.cpp
		test_rhi_completions.cpp
		test_rhi_conversions.cpp
		test_rhi_descriptor_heaps.cpp
		test_rhi_device_removal.cpp
		test_rhi_device.cpp
		test_rhi_leaf_mutex.cpp
		test_rhi_lifetime.cpp
		test_rhi_pipelines.cpp
		test_rhi_public_headers.cpp
		test_rhi_ray_tracing.cpp
		test_rhi_ray_tracing_repeatability.cpp
		test_rhi_resources.cpp
		test_rhi_sharing.cpp
		test_rhi_slot_map.cpp
		test_rhi_stress.cpp
		test_rhi_transient.cpp
		test_rhi_types.cpp
		test_runtime.cpp
		test_runtime_configuration.cpp
		test_scene_asset_cache.cpp
		test_scene_bounds.cpp
		test_scene_components.cpp
		test_scene_error.cpp
		test_scene_gltf.cpp
		test_scene_graph.cpp
		test_scene_mesh_data.cpp
		test_scene_public_headers.cpp
		test_scene_reflection.cpp
		test_scene_snapshot.cpp
		test_scene_snapshot_buffer.cpp
		test_scene_statistics.cpp
		test_scene_transforms.cpp
		test_scene.cpp
		test_scene_types.cpp
		test_scene_viewing_aids.cpp
		test_pause_on_marker.cpp
		test_sender_of.cpp
		test_effective_speed.cpp
		test_simulation_clock.cpp
		test_simulation_random.cpp
		test_simulation_time.cpp
		test_step_pacer.cpp
		test_time_anchor.cpp
		test_thread_pool.cpp
		test_tick_controller.cpp
		test_transient_resource_pool.cpp
		test_virtual_clock.cpp
		workbench/rendering/test_blue_noise.cpp
		workbench/rendering/test_cascades.cpp
		workbench/rendering/test_draw_lists.cpp
		workbench/rendering/test_extraction.cpp
		workbench/rendering/test_frame_loop.cpp
		workbench/rendering/test_geometry_arena.cpp
		workbench/rendering/test_pipeline_variant_registry.cpp
		workbench/rendering/test_progressive_lod.cpp
		workbench/rendering/test_range_walker.cpp
		workbench/rendering/test_renderer_passes.cpp
		workbench/rendering/test_renderer_shadows.cpp
		workbench/rendering/test_render_settings.cpp
		workbench/rendering/test_render_system.cpp
		workbench/rendering/test_renderer_benchmark.cpp
		workbench/rendering/test_renderer_debug_blit.cpp
		workbench/rendering/test_renderer_forward.cpp
		workbench/rendering/test_renderer_taa.cpp
		workbench/rendering/test_renderer_tonemap.cpp
		workbench/rendering/test_renderer_frames.cpp
		workbench/rendering/test_renderer_gtao.cpp
		workbench/rendering/test_renderer_lighting.cpp
		workbench/rendering/test_renderer_materials.cpp
		workbench/rendering/test_renderer_overlay.cpp
		workbench/rendering/test_renderer_picking.cpp
		workbench/rendering/test_renderer_screenshot.cpp
		workbench/rendering/test_renderer_shaders.cpp
		workbench/rendering/test_residency_cache.cpp
		workbench/rendering/test_shader_manifest_parser.cpp
		workbench/rendering/test_shared_frame_ring.cpp
		workbench/rendering/test_sort_key.cpp
		workbench/rendering/test_view.cpp
		stepper/test_stepper.cpp
		workbench/test_camera_controller.cpp
		workbench/test_discovery.cpp
		workbench/test_local_processes.cpp
		workbench/test_lockstep_coordinator.cpp
		workbench/test_representation_budget.cpp
		workbench/test_representation_geometry.cpp
		workbench/test_representation_labels.cpp
		workbench/test_representation_trails.cpp
		workbench/test_representation_shapes.cpp
		workbench/test_scene_stream.cpp
		workbench/test_sensor_capture.cpp
		workbench/test_sensor_observer.cpp
		workbench/test_run_history.cpp
		workbench/test_tick_loop.cpp
		workbench/test_tile_cache.cpp
		workbench/test_world_tile_representation.cpp
		workbench/test_simulation_thread.cpp
		workbench/test_workbench_configuration.cpp
		world_asset/test_world_asset_actors_routes.cpp
		world_asset/test_world_asset_class_table.cpp
		world_asset/test_world_asset_index.cpp
		world_asset/test_world_asset_manifest.cpp
		world_asset/test_world_asset_payload.cpp
		world_asset/test_world_asset_tiles.cpp
		world/test_world_bvh.cpp
		world/test_world_configuration.cpp
		world/test_world_ground.cpp
		world/fake_host_channel.cpp
		world/fake_host_channel.h
		world/recording_scene_sink.cpp
		world/recording_scene_sink.h
		world/gpu_sensors.h
		world/recorded_pack.h
		world/sensor_bench.cpp
		world/sensor_bench.h
		world/requests_fixture.h
		world/synthetic_world.cpp
		world/synthetic_world.h
		world/test_diagnostics_publisher.cpp
		world/test_host_coordinator.cpp
		world/test_ideal_gnss_imu.cpp
		world/test_ideal_objects.cpp
		world/test_raycast_mesh.cpp
		world/test_recorded_frames.cpp
		world/test_sample_publisher.cpp
		world/test_scene_publisher.cpp
		world/test_sensor_conformance.cpp
		world/test_step_executor.cpp
		world/test_world_actors.cpp
		world/test_world_contacts.cpp
		world/test_world_load.cpp
		world/test_world_requests.cpp
		world/test_world_service.cpp
		world/test_world_store.cpp)

# RHI test shaders (docs/tasks/06-rhi.md §6.8): compiled at build time into headers with the bytecode as byte arrays,
# so the tests need no shader library. Generated, never checked in, rebuilt when the HLSL changes.
set(AVIS_TEST_DXC "${CMAKE_SOURCE_DIR}/tools/dxc/bin/x64/dxc.exe")
if(NOT EXISTS "${AVIS_TEST_DXC}")
	message(FATAL_ERROR "The RHI tests compile their shaders with DXC, expected at ${AVIS_TEST_DXC}")
endif()
set(AVIS_TEST_SHADER_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/shaders")

function(avis_test_shader source entry profile name)
	set(input "${CMAKE_CURRENT_SOURCE_DIR}/shaders/${source}")
	set(output "${AVIS_TEST_SHADER_DIRECTORY}/${name}.h")
	add_custom_command(
		OUTPUT "${output}"
		COMMAND "${CMAKE_COMMAND}" -E make_directory "${AVIS_TEST_SHADER_DIRECTORY}"
		COMMAND "${AVIS_TEST_DXC}" -T ${profile} -E ${entry} -HV 2021 -WX -Fh "${output}" -Vn ${name} "${input}"
		DEPENDS "${input}"
		COMMENT "Compiling test shader ${name}"
		VERBATIM)
	target_sources(AVIS_TESTS PRIVATE "${output}")
endfunction()

avis_test_shader(rhi_test_triangle.hlsl vertex_main vs_6_6 rhi_test_vertex_shader)
avis_test_shader(rhi_test_triangle.hlsl pixel_main ps_6_6 rhi_test_pixel_shader)
avis_test_shader(rhi_test_fill.hlsl fill_main cs_6_6 rhi_test_compute_shader)
# Inline ray queries (docs/tasks/17-rhi-ray-tracing.md §17.4)
avis_test_shader(ray_query_test.cs.hlsl main cs_6_6 rhi_test_ray_query_shader)

# Graphics-layer test shaders (docs/tasks/08-graphics-shaders-and-pipelines.md): bytecode headers until avis_add_shaders
# builds them with a manifest (task 8.7)
avis_test_shader(graphics/binding_layout_test.hlsl main cs_6_6 graphics_test_binding_layout_shader)
avis_test_shader(graphics/pipeline_test_draw.hlsl vertex_main vs_6_6 graphics_test_draw_vertex_shader)
avis_test_shader(graphics/pipeline_test_draw.hlsl pixel_main ps_6_6 graphics_test_draw_pixel_shader)
avis_test_shader(graphics/pipeline_test_buffers.hlsl main cs_6_6 graphics_test_buffers_shader)

# The same graphics test shaders built the way applications build theirs (docs/tasks/08-graphics-shaders-and-
# pipelines.md §8.7): .cso files and a manifest.yaml with hashes and reflected bindings, which
# test_graphics_shader_build.cpp loads from AVIS_TEST_BUILT_SHADER_DIRECTORY
set(AVIS_TEST_BUILT_SHADER_DIRECTORY "${CMAKE_BINARY_DIR}/bin/data/shaders/tests")
avis_add_shaders(
	TARGET AVIS_TESTS
	SOURCES
		shaders/graphics/binding_layout_test.hlsl
		shaders/graphics/pipeline_test_buffers.hlsl
		shaders/graphics/pipeline_test_draw.hlsl
	OUTPUT_DIRECTORY "${AVIS_TEST_BUILT_SHADER_DIRECTORY}")
target_compile_definitions(AVIS_TESTS
	PRIVATE
		AVIS_TEST_BUILT_SHADER_DIRECTORY="${AVIS_TEST_BUILT_SHADER_DIRECTORY}")

# The renderer's shaders as the Workbench build deploys them: the rendering tests parse their manifest and load them
get_target_property(AVIS_TEST_RENDERER_SHADER_DIRECTORY AVIS_WORKBENCH_RENDERING AVIS_SHADER_OUTPUT_DIRECTORY)
target_compile_definitions(AVIS_TESTS
	PRIVATE
		AVIS_TEST_RENDERER_SHADER_DIRECTORY="${AVIS_TEST_RENDERER_SHADER_DIRECTORY}")

# The World's tests create a world_root on its built shaders (docs/tasks/19-world.md §19.2)
get_target_property(AVIS_TEST_WORLD_SHADER_DIRECTORY AVIS_WORLD_COMPONENTS AVIS_SHADER_OUTPUT_DIRECTORY)
target_compile_definitions(AVIS_TESTS
	PRIVATE
		AVIS_TEST_WORLD_SHADER_DIRECTORY="${AVIS_TEST_WORLD_SHADER_DIRECTORY}")

# The label tests load the checked-in font atlas (docs/tasks/12-workbench.md §12.10)
target_compile_definitions(AVIS_TESTS
	PRIVATE
		AVIS_TEST_FONT_DIRECTORY="${CMAKE_SOURCE_DIR}/data/assets/fonts")

# The checked-in default workbench.yaml must parse to the configuration's defaults
target_compile_definitions(AVIS_TESTS
	PRIVATE
		AVIS_TEST_DATA_DIRECTORY="${CMAKE_SOURCE_DIR}/data")

# The run-file tests load their fixture runs from the source tree (docs/tasks/15-scenario.md §15.3)
target_compile_definitions(AVIS_TESTS
	PRIVATE
		AVIS_TEST_RUNS_DIRECTORY="${CMAKE_CURRENT_SOURCE_DIR}/data/runs")

# test_geo_golden_vectors.cpp reads the vectors shared with the world builder's avis_world.geo (docs/tasks/16-geo-and-world-assets.md §16.1)
target_compile_definitions(AVIS_TESTS
	PRIVATE
		AVIS_TEST_GEO_DIRECTORY="${CMAKE_CURRENT_SOURCE_DIR}/data/geo")

# The sequence-pack reader tests read task 18.2's tiny synthetic sequence (docs/tasks/16-geo-and-world-assets.md §16.8)
target_compile_definitions(AVIS_TESTS
	PRIVATE
		AVIS_TEST_DATASET_DIRECTORY="${CMAKE_CURRENT_SOURCE_DIR}/data/dataset")

# The world asset pack tests read the hand-made two-tile pack (docs/tasks/16-geo-and-world-assets.md §16.5)
target_compile_definitions(AVIS_TESTS
	PRIVATE
		AVIS_TEST_WORLD_ASSET_DIRECTORY="${CMAKE_CURRENT_SOURCE_DIR}/data/world_asset")

# The World's store tests read the synthetic test world (docs/tasks/19-world.md §19.4)
target_compile_definitions(AVIS_TESTS
	PRIVATE
		AVIS_TEST_WORLDS_DIRECTORY="${CMAKE_CURRENT_SOURCE_DIR}/data/worlds")

# test_scene_gltf.cpp loads its fixtures (Khronos sample models, hand-written invalid files) from the source tree
target_compile_definitions(AVIS_TESTS
	PRIVATE
		AVIS_TEST_GLTF_DIRECTORY="${CMAKE_CURRENT_SOURCE_DIR}/data/gltf")

target_include_directories(AVIS_TESTS
	PRIVATE
		"${AVIS_TEST_SHADER_DIRECTORY}")

# The public-header check (test_rhi_public_headers.cpp) includes every header under include/avis/rhi/, from a list
# generated here, so a new header can't be left out. CONFIGURE_DEPENDS re-runs the glob on each build; file(CONFIGURE)
# rewrites the list only when it changes.
file(GLOB_RECURSE AVIS_RHI_PUBLIC_HEADERS CONFIGURE_DEPENDS
	RELATIVE "${AVIS_INCLUDE_DIR}"
	"${AVIS_INCLUDE_DIR}/avis/rhi/*.h")
list(SORT AVIS_RHI_PUBLIC_HEADERS)
list(LENGTH AVIS_RHI_PUBLIC_HEADERS AVIS_RHI_PUBLIC_HEADER_COUNT)
if(AVIS_RHI_PUBLIC_HEADER_COUNT EQUAL 0)
	message(FATAL_ERROR "No public RHI headers found under ${AVIS_INCLUDE_DIR}/avis/rhi")
endif()
set(AVIS_RHI_PUBLIC_HEADER_INCLUDES "")
foreach(header IN LISTS AVIS_RHI_PUBLIC_HEADERS)
	string(APPEND AVIS_RHI_PUBLIC_HEADER_INCLUDES "#include \"${header}\"
")
endforeach()
set(AVIS_TEST_GENERATED_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
file(CONFIGURE
	OUTPUT "${AVIS_TEST_GENERATED_DIRECTORY}/rhi_public_headers.h"
	CONTENT "// Generated by tests/CMakeLists.txt: every header under include/avis/rhi/
${AVIS_RHI_PUBLIC_HEADER_INCLUDES}"
	@ONLY)

# The same check for the graphics layer (test_graphics_public_headers.cpp), over every header in include/avis/graphics/.
file(GLOB_RECURSE AVIS_GRAPHICS_PUBLIC_HEADERS CONFIGURE_DEPENDS
	RELATIVE "${AVIS_INCLUDE_DIR}"
	"${AVIS_INCLUDE_DIR}/avis/graphics/*.h")
list(SORT AVIS_GRAPHICS_PUBLIC_HEADERS)
list(LENGTH AVIS_GRAPHICS_PUBLIC_HEADERS AVIS_GRAPHICS_PUBLIC_HEADER_COUNT)
if(AVIS_GRAPHICS_PUBLIC_HEADER_COUNT EQUAL 0)
	message(FATAL_ERROR "No public graphics headers found under ${AVIS_INCLUDE_DIR}/avis/graphics")
endif()
set(AVIS_GRAPHICS_PUBLIC_HEADER_INCLUDES "")
foreach(header IN LISTS AVIS_GRAPHICS_PUBLIC_HEADERS)
	string(APPEND AVIS_GRAPHICS_PUBLIC_HEADER_INCLUDES "#include \"${header}\"
")
endforeach()
file(CONFIGURE
	OUTPUT "${AVIS_TEST_GENERATED_DIRECTORY}/graphics_public_headers.h"
	CONTENT "// Generated by tests/CMakeLists.txt: every header under include/avis/graphics/
${AVIS_GRAPHICS_PUBLIC_HEADER_INCLUDES}"
	@ONLY)

# The same check for the scene library (test_scene_public_headers.cpp), over every header in include/avis/scene/ and
# include/avis/simulation/ (docs/tasks/10-scene-management.md §10.1).
file(GLOB_RECURSE AVIS_SCENE_PUBLIC_HEADERS CONFIGURE_DEPENDS
	RELATIVE "${AVIS_INCLUDE_DIR}"
	"${AVIS_INCLUDE_DIR}/avis/scene/*.h"
	"${AVIS_INCLUDE_DIR}/avis/simulation/*.h")
list(SORT AVIS_SCENE_PUBLIC_HEADERS)
list(LENGTH AVIS_SCENE_PUBLIC_HEADERS AVIS_SCENE_PUBLIC_HEADER_COUNT)
if(AVIS_SCENE_PUBLIC_HEADER_COUNT EQUAL 0)
	message(FATAL_ERROR "No public scene headers found under ${AVIS_INCLUDE_DIR}/avis/scene")
endif()
set(AVIS_SCENE_PUBLIC_HEADER_INCLUDES "")
foreach(header IN LISTS AVIS_SCENE_PUBLIC_HEADERS)
	string(APPEND AVIS_SCENE_PUBLIC_HEADER_INCLUDES "#include \"${header}\"
")
endforeach()
file(CONFIGURE
	OUTPUT "${AVIS_TEST_GENERATED_DIRECTORY}/scene_public_headers.h"
	CONTENT "// Generated by tests/CMakeLists.txt: every header under include/avis/scene/ and include/avis/simulation/
${AVIS_SCENE_PUBLIC_HEADER_INCLUDES}"
	@ONLY)

# The same check for the network layer (network/test_network_public_headers.cpp), over every header in
# include/avis/network/: none may reach zenoh-cpp, zenoh-c or yaml-cpp (docs/tasks/13-network.md §13.2).
file(GLOB_RECURSE AVIS_NETWORK_PUBLIC_HEADERS CONFIGURE_DEPENDS
	RELATIVE "${AVIS_INCLUDE_DIR}"
	"${AVIS_INCLUDE_DIR}/avis/network/*.h")
list(SORT AVIS_NETWORK_PUBLIC_HEADERS)
list(LENGTH AVIS_NETWORK_PUBLIC_HEADERS AVIS_NETWORK_PUBLIC_HEADER_COUNT)
if(AVIS_NETWORK_PUBLIC_HEADER_COUNT EQUAL 0)
	message(FATAL_ERROR "No public network headers found under ${AVIS_INCLUDE_DIR}/avis/network")
endif()
set(AVIS_NETWORK_PUBLIC_HEADER_INCLUDES "")
foreach(header IN LISTS AVIS_NETWORK_PUBLIC_HEADERS)
	string(APPEND AVIS_NETWORK_PUBLIC_HEADER_INCLUDES "#include \"${header}\"
")
endforeach()
file(CONFIGURE
	OUTPUT "${AVIS_TEST_GENERATED_DIRECTORY}/network_public_headers.h"
	CONTENT "// Generated by tests/CMakeLists.txt: every header under include/avis/network/
${AVIS_NETWORK_PUBLIC_HEADER_INCLUDES}"
	@ONLY)

# The catalogues' direction (02a §1, docs/tasks/13-network.md §13.14): the World ↔ host catalogue is what a host-side
# component includes, so nothing under protocol/world_host/ may include the Workbench ↔ World (protocol/world/) or the
# Workbench ↔ host (protocol/host/) catalogue. Checked at configure time, over the headers and their sources.
file(GLOB_RECURSE AVIS_WORLD_HOST_PROTOCOL_FILES CONFIGURE_DEPENDS
	"${AVIS_INCLUDE_DIR}/avis/network/protocol/world_host/*.h"
	"${CMAKE_SOURCE_DIR}/lib/avis/network/protocol/world_host/*.h"
	"${CMAKE_SOURCE_DIR}/lib/avis/network/protocol/world_host/*.cpp")
if(NOT AVIS_WORLD_HOST_PROTOCOL_FILES)
	message(FATAL_ERROR "No World ↔ host protocol files found under ${AVIS_INCLUDE_DIR}/avis/network/protocol/world_host")
endif()
foreach(protocol_file IN LISTS AVIS_WORLD_HOST_PROTOCOL_FILES)
	file(STRINGS "${protocol_file}" forbidden_includes
		REGEX "^[ \t]*#[ \t]*include[ \t]*[<\"](avis/network/)?protocol/(world|host)/")
	if(forbidden_includes)
		message(FATAL_ERROR "${protocol_file} includes another catalogue (02a §1): ${forbidden_includes}")
	endif()
endforeach()

# The model interface, the model library and the models have their own value types (docs/tasks/20-driver-host.md
# §20.2): nothing there includes the network. Checked at configure time; test_model_headers.cpp checks what the
# interface's headers include in turn.
file(GLOB_RECURSE AVIS_MODEL_FILES CONFIGURE_DEPENDS
	"${CMAKE_SOURCE_DIR}/apps/driver_host/model/*.h"
	"${CMAKE_SOURCE_DIR}/apps/driver_host/model/*.cpp"
	"${CMAKE_SOURCE_DIR}/apps/driver_host/model_library/*.h"
	"${CMAKE_SOURCE_DIR}/apps/driver_host/model_library/*.cpp"
	"${CMAKE_SOURCE_DIR}/apps/driver_host/models/*.h"
	"${CMAKE_SOURCE_DIR}/apps/driver_host/models/*.cpp")
if(NOT AVIS_MODEL_FILES)
	message(FATAL_ERROR "No model files found under ${CMAKE_SOURCE_DIR}/apps/driver_host")
endif()
foreach(model_file IN LISTS AVIS_MODEL_FILES)
	file(STRINGS "${model_file}" network_includes REGEX "^[ \t]*#[ \t]*include[ \t]*[<\"]avis/network/")
	if(network_includes)
		message(FATAL_ERROR "${model_file} includes the network; models have their own types: ${network_includes}")
	endif()
endforeach()

# Only run_files_protocol.h maps run files onto the protocol (docs/tasks/15-scenario.md §15.9): no other header or
# source of the simulation component includes avis/network/protocol/. Checked at configure time.
file(GLOB_RECURSE AVIS_SIMULATION_FILES CONFIGURE_DEPENDS
	"${AVIS_INCLUDE_DIR}/avis/simulation/*.h"
	"${CMAKE_SOURCE_DIR}/lib/avis/simulation/*.h"
	"${CMAKE_SOURCE_DIR}/lib/avis/simulation/*.cpp")
if(NOT AVIS_SIMULATION_FILES)
	message(FATAL_ERROR "No simulation files found under ${AVIS_INCLUDE_DIR}/avis/simulation")
endif()
foreach(simulation_file IN LISTS AVIS_SIMULATION_FILES)
	get_filename_component(simulation_name "${simulation_file}" NAME_WE)
	if(simulation_name STREQUAL "run_files_protocol")
		continue()
	endif()
	file(STRINGS "${simulation_file}" protocol_includes
		REGEX "^[ \t]*#[ \t]*include[ \t]*[<\"]avis/network/protocol/")
	if(protocol_includes)
		message(FATAL_ERROR "${simulation_file} includes the protocol; only run_files_protocol.h may: ${protocol_includes}")
	endif()
endforeach()

target_include_directories(AVIS_TESTS
	PRIVATE
		"${AVIS_TEST_GENERATED_DIRECTORY}")

include(CTest)
add_test(NAME "Avis Tests" COMMAND AVIS_TESTS)

# The system tests: the World, a Driver Host and the stepper as processes (docs/tasks/21-stepper-and-milestone-1.md)
add_subdirectory(system)

# The Workbench's Qt Test executable (docs/tasks/12-workbench.md): UI models and the Qt interop checks
add_subdirectory(workbench_ui)
