# The Qt-free parts are static libraries, so the tests can link them (docs/tasks/11-renderer.md §11.1,
# docs/tasks/12-workbench.md §12.1): the scene renderer, the scene representation, and the simulation side with the
# configuration. Rendering comes first: it defines the include root and the no-Qt check the others use.
add_subdirectory(rendering)
add_subdirectory(representation)
add_subdirectory(simulation)

# The Workbench's readers (12 §2): the command line, the configuration (workbench.yaml) and the files loaded at
# startup (the renderer's shaders, the label font atlas), the only YAML readers. Qt-free, so the tests compile them
# too. They use apps/shared/: the YAML reads (AVIS_YAML_READING) and the shader manifest parser (AVIS_SHADER_LOADING).
set(AVIS_WORKBENCH_READER_SOURCES
	"${CMAKE_CURRENT_SOURCE_DIR}/command_line.cpp"
	"${CMAKE_CURRENT_SOURCE_DIR}/configuration/render_settings_yaml.cpp"
	"${CMAKE_CURRENT_SOURCE_DIR}/configuration/representation_settings_yaml.cpp"
	"${CMAKE_CURRENT_SOURCE_DIR}/configuration/workbench_configuration.cpp"
	"${CMAKE_CURRENT_SOURCE_DIR}/fonts/font_atlas_loading.cpp"
	"${CMAKE_CURRENT_SOURCE_DIR}/shaders/renderer_shader_loading.cpp")
set_property(GLOBAL PROPERTY AVIS_WORKBENCH_READER_SOURCES "${AVIS_WORKBENCH_READER_SOURCES}")

qt_add_executable(AVIS_WORKBENCH
	main.cpp
	workbench_root.cpp
	${AVIS_WORKBENCH_READER_SOURCES}
	ui/camera_controller.cpp
	ui/camera_controller.h
	ui/configuration_store.cpp
	ui/configuration_store.h
	ui/connection_model.cpp
	ui/connection_model.h
	ui/error_reporter.cpp
	ui/error_reporter.h
	ui/fatal_error_dialog.cpp
	ui/fatal_error_dialog.h
	ui/inspector_model.cpp
	ui/inspector_model.h
	ui/layer_model.cpp
	ui/layer_model.h
	ui/log_model.cpp
	ui/log_model.h
	ui/commands/run_commands.h
	ui/parameter_yaml.cpp
	ui/parameter_yaml.h
	ui/render_debug_model.cpp
	ui/render_debug_model.h
	ui/render_options_model.cpp
	ui/render_options_model.h
	ui/renderer_bridge.cpp
	ui/renderer_bridge.h
	ui/run_editor_model.cpp
	ui/process_panels.cpp
	ui/run_editor_model.h
	ui/scene_tree_model.cpp
	ui/scene_tree_model.h
	ui/screenshot_controller.cpp
	ui/screenshot_controller.h
	ui/selection_model.cpp
	ui/selection_model.h
	ui/signal_plot_model.cpp
	ui/signal_plot_model.h
	ui/simulation_bridge.cpp
	ui/simulation_bridge.h
	ui/simulation_status_model.cpp
	ui/simulation_status_model.h
	ui/statistics_model.cpp
	ui/statistics_model.h
	ui/timeline_model.cpp
	ui/timeline_model.h
	ui/view_options.cpp
	ui/view_options.h
	ui/viewport_renderer.cpp
)

# The QML files are served at the module's root, next to its qmldir, so they see the module's types and each other
set(AVIS_WORKBENCH_QML_FILES
	qml/main.qml
	qml/Banner.qml
	qml/ConnectDialog.qml
	qml/ExposureDialog.qml
	qml/Inspector.qml
	qml/LogPanel.qml
	qml/PanelPlaceholder.qml
	qml/PendingMenuItem.qml
	qml/ProblemsPanel.qml
	qml/RenderDebugPanel.qml
	qml/RunEditor.qml
	qml/WorldPanel.qml
	qml/HostPanel.qml
	qml/PanelSections.qml
	qml/SceneTree.qml
	qml/ScreenshotDialog.qml
	qml/SignalPlots.qml
	qml/SimulationBar.qml
	qml/StatisticsOverlay.qml
	qml/Timeline.qml
	qml/Toast.qml
)
foreach(qml_file IN LISTS AVIS_WORKBENCH_QML_FILES)
	get_filename_component(qml_name "${qml_file}" NAME)
	set_source_files_properties(${qml_file} PROPERTIES QT_RESOURCE_ALIAS ${qml_name})
endforeach()

qt_add_qml_module(AVIS_WORKBENCH
    URI Avis.Workbench
    RESOURCE_PREFIX /avis/imports
	QML_FILES
        ${AVIS_WORKBENCH_QML_FILES}
	SOURCES
		ui/viewport_item.cpp
		ui/viewport_item.h
)

# The Qt-side blit shaders are Workbench data (11 §13); their resource paths stay :/avis/workbench/shaders/<file>.qsb
set(AVIS_WORKBENCH_QT_SHADER_DIRECTORY "${AVIS_SRC_DIR}/data/shaders/workbench/qt")
qt6_add_shaders(AVIS_WORKBENCH "shaders"
    HLSL 61
	GLSL "460"
	NOMSL
	OPTIMIZED
    PREFIX
        "/avis/workbench/shaders"
    BASE
        "${AVIS_WORKBENCH_QT_SHADER_DIRECTORY}"
    FILES
        "${AVIS_WORKBENCH_QT_SHADER_DIRECTORY}/fullscreen_triangle.vert"
        "${AVIS_WORKBENCH_QT_SHADER_DIRECTORY}/fullscreen_texture.frag"
)

# The label font atlas (08 §8.1, 13 §5): baked by `dt font-atlas`, checked in under data/assets/fonts/, and deployed
# next to the executable with the font's licence
set(AVIS_WORKBENCH_FONT_SOURCE_DIRECTORY "${AVIS_SRC_DIR}/data/assets/fonts")
set(AVIS_WORKBENCH_FONT_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin/data/assets/fonts")
set(AVIS_WORKBENCH_FONT_OUTPUTS "")
foreach(font_file IN ITEMS labels.json labels.png labels@2x.png OFL.txt)
	add_custom_command(
		OUTPUT "${AVIS_WORKBENCH_FONT_OUTPUT_DIRECTORY}/${font_file}"
		COMMAND "${CMAKE_COMMAND}" -E copy_if_different
			"${AVIS_WORKBENCH_FONT_SOURCE_DIRECTORY}/${font_file}"
			"${AVIS_WORKBENCH_FONT_OUTPUT_DIRECTORY}/${font_file}"
		DEPENDS "${AVIS_WORKBENCH_FONT_SOURCE_DIRECTORY}/${font_file}"
		COMMENT "Deploying the label font's ${font_file}"
		VERBATIM)
	list(APPEND AVIS_WORKBENCH_FONT_OUTPUTS "${AVIS_WORKBENCH_FONT_OUTPUT_DIRECTORY}/${font_file}")
endforeach()
add_custom_target(AVIS_WORKBENCH_FONTS DEPENDS ${AVIS_WORKBENCH_FONT_OUTPUTS})
add_dependencies(AVIS_WORKBENCH AVIS_WORKBENCH_FONTS)

# The default configuration (12 §8): checked in as data/workbench.yaml and deployed next to the executable, the only
# place the Workbench looks without --configuration. The Workbench rewrites the deployed copy with the UI's changes;
# it's replaced only when data/workbench.yaml changes.
set(AVIS_WORKBENCH_CONFIGURATION_SOURCE "${AVIS_SRC_DIR}/data/workbench.yaml")
set(AVIS_WORKBENCH_CONFIGURATION_OUTPUT "${CMAKE_BINARY_DIR}/bin/workbench.yaml")
add_custom_command(
	OUTPUT "${AVIS_WORKBENCH_CONFIGURATION_OUTPUT}"
	COMMAND "${CMAKE_COMMAND}" -E copy_if_different
		"${AVIS_WORKBENCH_CONFIGURATION_SOURCE}"
		"${AVIS_WORKBENCH_CONFIGURATION_OUTPUT}"
	DEPENDS "${AVIS_WORKBENCH_CONFIGURATION_SOURCE}"
	COMMENT "Deploying the default workbench.yaml"
	VERBATIM)
add_custom_target(AVIS_WORKBENCH_CONFIGURATION DEPENDS "${AVIS_WORKBENCH_CONFIGURATION_OUTPUT}")
add_dependencies(AVIS_WORKBENCH AVIS_WORKBENCH_CONFIGURATION)

target_compile_features(AVIS_WORKBENCH
	PUBLIC cxx_std_${AVIS_REQUIRED_CXX_STANDARD})

set_target_properties(AVIS_WORKBENCH
	PROPERTIES
		OUTPUT_NAME "workbench"
		WIN32_EXECUTABLE TRUE

		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
		ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"

		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF)

target_compile_definitions(AVIS_WORKBENCH
	PRIVATE
		$<$<CONFIG:debug>:QT_QML_DEBUG>
)

# Sent to the World and the hosts with connect (02 §5.4)
target_compile_definitions(AVIS_WORKBENCH PRIVATE AVIS_WORKBENCH_VERSION="${PACKAGE_VERSION}")

target_include_directories(AVIS_WORKBENCH
	PRIVATE
		# The QML type registration includes each QML_ELEMENT header by its bare name (<viewport_item.h>)
		"${CMAKE_CURRENT_SOURCE_DIR}/ui"
)

target_link_libraries(AVIS_WORKBENCH
	PRIVATE
		AVIS_LIB
		AVIS_WORKBENCH_RENDERING
		AVIS_WORKBENCH_REPRESENTATION
		AVIS_WORKBENCH_SIMULATION

		EnTT::EnTT
		Qt6::Gui
		Qt6::GuiPrivate
		Qt6::Quick

		# The readers (configuration/, shaders/, fonts/)
		AVIS_SHADER_LOADING
		AVIS_YAML_READING
		yaml-cpp::yaml-cpp

		# ui/viewport_renderer.cpp: the debug layer before Qt's device, and the shared frame ring's handles
		d3d12
)

qt_deploy_windows(AVIS_WORKBENCH ${CMAKE_CURRENT_SOURCE_DIR})
avis_deploy_runtime_dependencies(AVIS_WORKBENCH)
