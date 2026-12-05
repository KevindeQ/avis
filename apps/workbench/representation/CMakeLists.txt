# The scene representation (docs/design/12-workbench.md §9, docs/tasks/12-workbench.md §12.1): streamed content to
# meshes and materials, as a Qt-free static library that AVIS_WORKBENCH and AVIS_TESTS link, like the renderer's.

add_library(AVIS_WORKBENCH_REPRESENTATION STATIC
	dynamic_mesh.cpp
	geometry_budget.cpp
	geometry_representation.cpp
	gltf_models.cpp
	helper_geometry.cpp
	helper_parts.cpp
	label_representation.cpp
	lidar_representation.cpp
	material_cache.cpp
	presentation_state.cpp
	representation_settings.cpp
	representation_system.cpp
	shape_representation.cpp
	shared_assets.cpp
	stale_representation.cpp
	trail_representation.cpp
	world_tile_representation.cpp

	# The world tiles' cache and fetcher (12 §12), used only here
	../world_tiles/tile_cache.cpp
	../world_tiles/tile_fetcher.cpp)

target_compile_features(AVIS_WORKBENCH_REPRESENTATION
	PUBLIC cxx_std_${AVIS_REQUIRED_CXX_STANDARD})

set_target_properties(AVIS_WORKBENCH_REPRESENTATION
	PROPERTIES
		ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"

		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF

		# No Qt here: qt_standard_project_setup turns these on for every target
		AUTOMOC OFF
		AUTOUIC OFF
		AUTORCC OFF)

# Sources include "representation/<file>.h"; the include root, apps/workbench/, comes with the rendering library
target_include_directories(AVIS_WORKBENCH_REPRESENTATION
	PUBLIC
		"${CMAKE_CURRENT_SOURCE_DIR}/.."

	# AVIS_CHECK ("avis/detail/check.h") for the debug checks (docs/tasks/12-workbench.md, Conventions)
	PRIVATE
		"${AVIS_SRC_DIR}/lib")

target_link_libraries(AVIS_WORKBENCH_REPRESENTATION
	PUBLIC
		AVIS_LIB
		AVIS_WORKBENCH_RENDERING

	# The belief geometry chunks' content hashes
	PRIVATE
		xxHash::xxhash)

# Defined by rendering/CMakeLists.txt: no Qt6:: target anywhere in the link dependencies
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _avis_check_no_qt_dependency AVIS_WORKBENCH_REPRESENTATION)
cmake_language(DEFER DIRECTORY "${CMAKE_SOURCE_DIR}" CALL _avis_check_no_yaml_dependency AVIS_WORKBENCH_REPRESENTATION)
