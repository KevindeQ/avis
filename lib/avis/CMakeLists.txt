add_library(AVIS_LIB STATIC)

target_compile_features(AVIS_LIB
	PUBLIC cxx_std_${AVIS_REQUIRED_CXX_STANDARD})

set_target_properties(AVIS_LIB
	PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
		ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"

		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF)

target_compile_definitions(AVIS_LIB
	PUBLIC
		UNICODE
		_UNICODE

		# Windows 10+ APIs (the minimum OS is Windows 11, D-05). Without it asio assumes Windows 7 (0x0601) and hides
		# newer APIs from <windows.h>, e.g. FileRenameInfoEx for POSIX-semantics renames.
		_WIN32_WINNT=0x0A00

		# Disable the usage of Qt specific keywords since they interfere with commonly
		# used function names such as emit.
		QT_NO_KEYWORDS
)

# Third-party include directories come with the linked targets below
target_include_directories(AVIS_LIB
	PUBLIC
		${AVIS_INCLUDE_DIR}

	# Private helpers shared across components (lib/avis/detail/, e.g. "avis/detail/safe_error.h"), included the same
	# way as in the white-box tests
	PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR}/..
)

target_link_libraries(AVIS_LIB
	PUBLIC
		ASIO
		Eigen3::Eigen
		EnTT::EnTT
		STDEXEC::stdexec

		# Public because include/avis/log.h exposes spdlog::logger
		spdlog::spdlog

	PRIVATE
		# No public Avis header includes these. A static library's private dependencies still reach the executables
		# as link-only ones, so d3d12.lib, dxgi.lib and dxguid.lib (D3D12MemoryAllocator's public links) do too.
		D3D12MemoryAllocator
		fastgltf::fastgltf

		# The glTF importer reads the registered extensions' JSON itself, and world_asset parses AVIS_face_attributes
		# (docs/tasks/16-geo-and-world-assets.md §16.4)
		simdjson::simdjson
		xxHash::xxhash
		yaml-cpp::yaml-cpp

		# The network layer wraps zenoh-cpp behind private glue (lib/avis/network/zenoh_glue.h); the DLL is
		# deployed next to each executable by avis_deploy_runtime_dependencies
		zenohcxx::zenohc

		# WIC decodes the glTF import's PNG and JPEG images (scene/assets/wic_decoder.cpp)
		ole32
		windowscodecs
)

target_sources(AVIS_LIB
	PRIVATE
		detail/check.cpp

		error.cpp
		log.cpp
		runtime.cpp
		runtime_configuration.cpp

		dataset/blob_reader.cpp
		dataset/box_reader.cpp
		dataset/error.cpp
		dataset/pack_file.cpp
		dataset/rig.cpp
		dataset/sequence_manifest.cpp
		dataset/stream_reader.cpp
		geo/cell_id.cpp
		geo/frames.cpp
		geo/geodetic.cpp
		geo/plate_motion.cpp
		graphics/binding_layout.cpp
		graphics/error.cpp
		graphics/frame_scheduler.cpp
		graphics/gpu_completion_thread.cpp
		graphics/gpu_profiler.cpp
		graphics/linear_arena.cpp
		graphics/pass_context.cpp
		graphics/pipeline_cache.cpp
		graphics/readback_queue.cpp
		graphics/render_graph.cpp
		graphics/render_graph_compiler.cpp
		graphics/render_graph_executor.cpp
		graphics/render_pass_builder.cpp
		graphics/resource_bag.cpp
		graphics/root_signature_registry.cpp
		graphics/shader_library.cpp
		graphics/shader_loading.cpp
		graphics/transient_resource_pool.cpp
		graphics/upload_queue.cpp

		io/async_file.cpp
		io/detail/file_sender.cpp
		io/detail/operation_registry.cpp
		io/error.cpp
		io/file_operations.cpp
		io/io_context.cpp
		io/mapped_file.cpp

		network/declarations.cpp
		network/byte_views.cpp
		network/error.cpp
		network/framing.cpp
		network/key_expressions.cpp
		network/message_buffer.cpp
		network/protocol/scene_stream.cpp
		network/protocol/world_host/sensor_payloads.cpp
		network/protocol/world_host/vehicle_report.cpp
		network/qoi.cpp
		network/query.cpp
		network/scout.cpp
		network/session.cpp
		network/session_configuration.cpp
		network/shared_memory.cpp
		network/zenoh_configuration.cpp
		network/zenoh_log.cpp

		rhi/command_list.cpp
		rhi/completion_driver.cpp
		rhi/error.cpp
		rhi/formats.cpp
		rhi/memory.cpp
		rhi/pipeline.cpp
		rhi/queue.cpp
		rhi/ray_tracing.cpp
		rhi/render_hardware_interface.cpp
		rhi/resources.cpp
		rhi/shared.cpp
		rhi/synchronization.cpp
		rhi/transient.cpp
		rhi/d3d12/acceleration_structures.cpp
		rhi/d3d12/adapter_selector.cpp
		rhi/d3d12/capability_gate.cpp
		rhi/d3d12/check.cpp
		rhi/d3d12/command_list_pool.cpp
		rhi/d3d12/completion_tracker.cpp
		rhi/d3d12/conversions/barriers.cpp
		rhi/d3d12/conversions/formats.cpp
		rhi/d3d12/conversions/pipelines.cpp
		rhi/d3d12/conversions/queues.cpp
		rhi/d3d12/conversions/resources.cpp
		rhi/d3d12/conversions/samplers.cpp
		rhi/d3d12/debug.cpp
		rhi/d3d12/deferred_release.cpp
		rhi/d3d12/descriptor_heaps.cpp
		rhi/d3d12/device.cpp
		rhi/d3d12/device_queues.cpp
		rhi/d3d12/device_state.cpp
		rhi/d3d12/gpu_wait_operation.cpp
		rhi/d3d12/lifetime_manager.cpp
		rhi/d3d12/memory_allocator.cpp
		rhi/d3d12/pipeline_factory.cpp
		rhi/d3d12/resource_manager.cpp
		rhi/d3d12/root_signature.cpp
		rhi/d3d12/shared_objects.cpp
		rhi/d3d12/transient_upload.cpp
		rhi/d3d12/view_descriptions.cpp

		scene/assets/asset_cache.cpp
		scene/assets/gltf_extensions.cpp
		scene/assets/gltf_import.cpp
		scene/assets/image.cpp
		scene/assets/mesh_builder.cpp
		scene/assets/mesh_data.cpp
		scene/assets/wic_decoder.cpp
		scene/bounds.cpp
		scene/components/driver.cpp
		scene/error.cpp
		scene/labels.cpp
		scene/reflection.cpp
		scene/scene.cpp
		scene/scene_graph.cpp
		scene/snapshot.cpp
		scene/trails.cpp
		scene/types.cpp

		simulation/catalogue.cpp
		simulation/clock.cpp
		simulation/diagnostic.cpp
		simulation/effective_speed.cpp
		simulation/literals.cpp
		simulation/parameter_schema.cpp
		simulation/pause_on_marker.cpp
		simulation/random.cpp
		simulation/run_document.cpp
		simulation/run_file_hash.cpp
		simulation/run_files.cpp
		simulation/run_files_format.cpp
		simulation/run_files_protocol.cpp
		simulation/run_files_validation.cpp
		simulation/run_files_yaml.cpp
		simulation/run_load.cpp
		simulation/run_save.cpp
		simulation/step_pacer.cpp
		simulation/tick_controller.cpp
		simulation/time.cpp
		simulation/time_anchor.cpp

		threading/parallel_backend.cpp
		threading/parallel_helpers.cpp
		threading/pool_thread.cpp
		threading/thread_handle.cpp
		threading/thread_pool.cpp
		threading/thread_priority.cpp
		threading/thread_state.cpp
		world_asset/actors.cpp
		world_asset/class_table.cpp
		world_asset/error.cpp
		world_asset/face_attributes.cpp
		world_asset/manifest.cpp
		world_asset/routes.cpp
		world_asset/tile_index.cpp
		world_asset/tile_mesh.cpp
		world_asset/tile_payload.cpp
		world_asset/world_asset_pack.cpp)

# The class table (docs/tasks/16-geo-and-world-assets.md §16.3) is generated from data/world/class_table.yaml, the
# file the world builder reads too, so C++ and Python can't drift. AVIS_CLASS_TABLE_GENERATOR checks the file as
# avis_world.class_table does and writes class_table_data.inc, which only class_table.cpp includes.
add_executable(AVIS_CLASS_TABLE_GENERATOR world_asset/class_table_generator.cpp)
target_compile_features(AVIS_CLASS_TABLE_GENERATOR PRIVATE cxx_std_${AVIS_REQUIRED_CXX_STANDARD})
target_link_libraries(AVIS_CLASS_TABLE_GENERATOR PRIVATE yaml-cpp::yaml-cpp)
set_target_properties(AVIS_CLASS_TABLE_GENERATOR
	PROPERTIES
		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/tools"
		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF)

set(AVIS_CLASS_TABLE_SOURCE "${AVIS_SRC_DIR}/data/world/class_table.yaml")
set(AVIS_LIB_GENERATED_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/generated")
set(AVIS_CLASS_TABLE_OUTPUT "${AVIS_LIB_GENERATED_DIRECTORY}/avis/world_asset/class_table_data.inc")
add_custom_command(
	OUTPUT "${AVIS_CLASS_TABLE_OUTPUT}"
	COMMAND "${CMAKE_COMMAND}" -E make_directory "${AVIS_LIB_GENERATED_DIRECTORY}/avis/world_asset"
	COMMAND AVIS_CLASS_TABLE_GENERATOR "${AVIS_CLASS_TABLE_SOURCE}" "${AVIS_CLASS_TABLE_OUTPUT}"
	DEPENDS "${AVIS_CLASS_TABLE_SOURCE}" AVIS_CLASS_TABLE_GENERATOR
	COMMENT "Generating the class table from data/world/class_table.yaml"
	VERBATIM)
target_sources(AVIS_LIB PRIVATE "${AVIS_CLASS_TABLE_OUTPUT}")
target_include_directories(AVIS_LIB PRIVATE "${AVIS_LIB_GENERATED_DIRECTORY}")
