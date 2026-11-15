# The Qt-free parts are static libraries, so the tests can link them (docs/tasks/11-renderer.md §11.1,
# docs/tasks/12-visualizer.md §12.1): the scene renderer, the scene representation, and the simulation side with the
# configuration. Rendering comes first: it defines the include root and the no-Qt check the others use.
add_subdirectory(rendering)
add_subdirectory(representation)
add_subdirectory(simulation)

# The Visualizer's readers (12 §2): the command line, the configuration (visualizer.yaml) and the files loaded at
# startup (the shader manifest, the label font atlas), the only YAML readers. Qt-free, so the tests compile them too.
set(AVIS_VISUALIZER_READER_SOURCES
	"${CMAKE_CURRENT_SOURCE_DIR}/command_line.cpp"
	"${CMAKE_CURRENT_SOURCE_DIR}/yaml_reading.cpp"
	"${CMAKE_CURRENT_SOURCE_DIR}/configuration/render_settings_yaml.cpp"
	"${CMAKE_CURRENT_SOURCE_DIR}/configuration/representation_settings_yaml.cpp"
	"${CMAKE_CURRENT_SOURCE_DIR}/configuration/visualizer_configuration.cpp"
	"${CMAKE_CURRENT_SOURCE_DIR}/fonts/font_atlas_loading.cpp"
	"${CMAKE_CURRENT_SOURCE_DIR}/shaders/renderer_shader_loading.cpp"
	"${CMAKE_CURRENT_SOURCE_DIR}/shaders/shader_manifest_parser.cpp")
set_property(GLOBAL PROPERTY AVIS_VISUALIZER_READER_SOURCES "${AVIS_VISUALIZER_READER_SOURCES}")

qt_add_executable(AVIS_VISUALIZER
	main.cpp
	visualizer_driver.cpp
	${AVIS_VISUALIZER_READER_SOURCES}
	ui/camera_controller.cpp
	ui/camera_controller.h
	ui/configuration_store.cpp
	ui/configuration_store.h
	ui/error_reporter.cpp
	ui/error_reporter.h
	ui/fatal_error_dialog.cpp
	ui/fatal_error_dialog.h
	ui/inspector_model.cpp
	ui/inspector_model.h
	ui/log_model.cpp
	ui/log_model.h
	ui/render_debug_model.cpp
	ui/render_debug_model.h
	ui/render_options_model.cpp
	ui/render_options_model.h
	ui/renderer_bridge.cpp
	ui/renderer_bridge.h
	ui/scene_tree_model.cpp
	ui/scene_tree_model.h
	ui/screenshot_controller.cpp
	ui/screenshot_controller.h
	ui/selection_model.cpp
	ui/selection_model.h
	ui/simulation_bridge.cpp
	ui/simulation_bridge.h
	ui/simulation_status_model.cpp
	ui/simulation_status_model.h
	ui/statistics_model.cpp
	ui/statistics_model.h
	ui/view_options.cpp
	ui/view_options.h
	ui/viewport_renderer.cpp
)

# The QML files are served at the module's root, next to its qmldir, so they see the module's types and each other
set(AVIS_VISUALIZER_QML_FILES
	qml/main.qml
	qml/Banner.qml
	qml/ExposureDialog.qml
	qml/Inspector.qml
	qml/LogPanel.qml
	qml/PanelPlaceholder.qml
	qml/PendingMenuItem.qml
	qml/RenderDebugPanel.qml
	qml/SceneTree.qml
	qml/ScreenshotDialog.qml
	qml/SimulationBar.qml
	qml/StatisticsOverlay.qml
	qml/Toast.qml
)
foreach(qml_file IN LISTS AVIS_VISUALIZER_QML_FILES)
	get_filename_component(qml_name "${qml_file}" NAME)
	set_source_files_properties(${qml_file} PROPERTIES QT_RESOURCE_ALIAS ${qml_name})
endforeach()

qt_add_qml_module(AVIS_VISUALIZER
    URI Avis.Visualizer
    RESOURCE_PREFIX /avis/imports
	QML_FILES
        ${AVIS_VISUALIZER_QML_FILES}
	SOURCES
		ui/viewport_item.cpp
		ui/viewport_item.h
)

# The Qt-side blit shaders are Visualizer data (11 §13); their resource paths stay :/avis/visualizer/shaders/<file>.qsb
set(AVIS_VISUALIZER_QT_SHADER_DIRECTORY "${AVIS_SRC_DIR}/data/shaders/visualizer/qt")
qt6_add_shaders(AVIS_VISUALIZER "shaders"
    HLSL 61
	GLSL "460"
	NOMSL
	OPTIMIZED
    PREFIX
        "/avis/visualizer/shaders"
    BASE
        "${AVIS_VISUALIZER_QT_SHADER_DIRECTORY}"
    FILES
        "${AVIS_VISUALIZER_QT_SHADER_DIRECTORY}/fullscreen_triangle.vert"
        "${AVIS_VISUALIZER_QT_SHADER_DIRECTORY}/fullscreen_texture.frag"
)

# The label font atlas (08 §8.1, 13 §5): baked by `dt font-atlas`, checked in under data/assets/fonts/, and deployed
# next to the executable with the font's licence
set(AVIS_VISUALIZER_FONT_SOURCE_DIRECTORY "${AVIS_SRC_DIR}/data/assets/fonts")
set(AVIS_VISUALIZER_FONT_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/data/assets/fonts")
set(AVIS_VISUALIZER_FONT_OUTPUTS "")
foreach(font_file IN ITEMS labels.json labels.png labels@2x.png OFL.txt)
	add_custom_command(
		OUTPUT "${AVIS_VISUALIZER_FONT_OUTPUT_DIRECTORY}/${font_file}"
		COMMAND "${CMAKE_COMMAND}" -E copy_if_different
			"${AVIS_VISUALIZER_FONT_SOURCE_DIRECTORY}/${font_file}"
			"${AVIS_VISUALIZER_FONT_OUTPUT_DIRECTORY}/${font_file}"
		DEPENDS "${AVIS_VISUALIZER_FONT_SOURCE_DIRECTORY}/${font_file}"
		COMMENT "Deploying the label font's ${font_file}"
		VERBATIM)
	list(APPEND AVIS_VISUALIZER_FONT_OUTPUTS "${AVIS_VISUALIZER_FONT_OUTPUT_DIRECTORY}/${font_file}")
endforeach()
add_custom_target(AVIS_VISUALIZER_FONTS DEPENDS ${AVIS_VISUALIZER_FONT_OUTPUTS})
add_dependencies(AVIS_VISUALIZER AVIS_VISUALIZER_FONTS)

# The default configuration (12 §8): checked in as data/visualizer.yaml and deployed next to the executable, the only
# place the Visualizer looks without --configuration. The Visualizer rewrites the deployed copy with the UI's changes;
# it's replaced only when data/visualizer.yaml changes.
set(AVIS_VISUALIZER_CONFIGURATION_SOURCE "${AVIS_SRC_DIR}/data/visualizer.yaml")
set(AVIS_VISUALIZER_CONFIGURATION_OUTPUT "${CMAKE_BINARY_DIR}/bin/visualizer.yaml")
add_custom_command(
	OUTPUT "${AVIS_VISUALIZER_CONFIGURATION_OUTPUT}"
	COMMAND "${CMAKE_COMMAND}" -E copy_if_different
		"${AVIS_VISUALIZER_CONFIGURATION_SOURCE}"
		"${AVIS_VISUALIZER_CONFIGURATION_OUTPUT}"
	DEPENDS "${AVIS_VISUALIZER_CONFIGURATION_SOURCE}"
	COMMENT "Deploying the default visualizer.yaml"
	VERBATIM)
add_custom_target(AVIS_VISUALIZER_CONFIGURATION DEPENDS "${AVIS_VISUALIZER_CONFIGURATION_OUTPUT}")
add_dependencies(AVIS_VISUALIZER AVIS_VISUALIZER_CONFIGURATION)

target_compile_features(AVIS_VISUALIZER
	PUBLIC cxx_std_${AVIS_REQUIRED_CXX_STANDARD})

set_target_properties(AVIS_VISUALIZER
	PROPERTIES
		OUTPUT_NAME "visualizer"
		WIN32_EXECUTABLE TRUE

		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
		ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"

		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF)

target_compile_definitions(AVIS_VISUALIZER
	PRIVATE
		$<$<CONFIG:debug>:QT_QML_DEBUG>
)

target_include_directories(AVIS_VISUALIZER
	PRIVATE
		# The QML type registration includes each QML_ELEMENT header by its bare name (<viewport_item.h>)
		"${CMAKE_CURRENT_SOURCE_DIR}/ui"
)

target_link_libraries(AVIS_VISUALIZER
	PRIVATE
		AVIS_LIB
		AVIS_VISUALIZER_RENDERING
		AVIS_VISUALIZER_REPRESENTATION
		AVIS_VISUALIZER_SIMULATION

		EnTT::EnTT
		Qt6::Gui
		Qt6::GuiPrivate
		Qt6::Quick

		# The readers (configuration/, shaders/, fonts/)
		yaml-cpp::yaml-cpp

		# ui/viewport_renderer.cpp: the debug layer before Qt's device, and the shared frame ring's handles
		d3d12
)

qt_deploy_windows(AVIS_VISUALIZER ${CMAKE_CURRENT_SOURCE_DIR})
