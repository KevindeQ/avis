# AVIS_WORKBENCH_UI_TESTS (docs/tasks/12-workbench.md, Conventions): Qt Test classes for the Workbench's UI side.
# Catch2 can't host them, since they need a QGuiApplication and, for the interop checks, Qt's D3D12 device.
qt_add_executable(AVIS_WORKBENCH_UI_TESTS
	main.cpp
	ui_tests.h
	test_connection_model.cpp
	test_inspector_model.cpp
	test_layer_model.cpp
	test_log_model.cpp
	test_scene_tree_model.cpp
	test_qt_interop.cpp
	test_error_presentation.cpp
	test_render_debug_model.cpp
	test_run_commands.cpp
	test_process_panels.cpp
	test_run_history_models.cpp
	test_screenshot_controller.cpp
	test_selection_model.cpp
	test_viewport_renderer.cpp

	# The Workbench's viewport, tested as it is: these two sources are Qt-side and live in the executable, so they're
	# compiled here too (the item's QML registration stays with the application)
	${AVIS_SRC_DIR}/apps/workbench/ui/viewport_item.cpp
	${AVIS_SRC_DIR}/apps/workbench/ui/viewport_renderer.cpp

	# What the viewport item forwards its input to (12.12), and the bridges that controller reads
	${AVIS_SRC_DIR}/apps/workbench/ui/camera_controller.cpp
	${AVIS_SRC_DIR}/apps/workbench/ui/camera_controller.h
	${AVIS_SRC_DIR}/apps/workbench/ui/renderer_bridge.cpp
	${AVIS_SRC_DIR}/apps/workbench/ui/renderer_bridge.h
	${AVIS_SRC_DIR}/apps/workbench/ui/simulation_bridge.cpp
	${AVIS_SRC_DIR}/apps/workbench/ui/simulation_bridge.h

	# The UI models (12.13 to 12.16), the same way
	${AVIS_SRC_DIR}/apps/workbench/ui/configuration_store.cpp
	${AVIS_SRC_DIR}/apps/workbench/ui/configuration_store.h
	${AVIS_SRC_DIR}/apps/workbench/ui/connection_model.cpp
	${AVIS_SRC_DIR}/apps/workbench/ui/connection_model.h
	${AVIS_SRC_DIR}/apps/workbench/ui/error_reporter.cpp
	${AVIS_SRC_DIR}/apps/workbench/ui/error_reporter.h
	${AVIS_SRC_DIR}/apps/workbench/ui/fatal_error_dialog.cpp
	${AVIS_SRC_DIR}/apps/workbench/ui/fatal_error_dialog.h
	${AVIS_SRC_DIR}/apps/workbench/ui/inspector_model.cpp
	${AVIS_SRC_DIR}/apps/workbench/ui/inspector_model.h
	${AVIS_SRC_DIR}/apps/workbench/ui/layer_model.cpp
	${AVIS_SRC_DIR}/apps/workbench/ui/layer_model.h
	${AVIS_SRC_DIR}/apps/workbench/ui/log_model.cpp
	${AVIS_SRC_DIR}/apps/workbench/ui/log_model.h
	${AVIS_SRC_DIR}/apps/workbench/ui/parameter_yaml.cpp
	${AVIS_SRC_DIR}/apps/workbench/ui/parameter_yaml.h
	${AVIS_SRC_DIR}/apps/workbench/ui/run_editor_model.cpp
	${AVIS_SRC_DIR}/apps/workbench/ui/process_panels.cpp
	${AVIS_SRC_DIR}/apps/workbench/ui/process_panels.h
	${AVIS_SRC_DIR}/apps/workbench/ui/run_editor_model.h
	${AVIS_SRC_DIR}/apps/workbench/ui/render_debug_model.cpp
	${AVIS_SRC_DIR}/apps/workbench/ui/render_debug_model.h
	${AVIS_SRC_DIR}/apps/workbench/ui/render_options_model.cpp
	${AVIS_SRC_DIR}/apps/workbench/ui/render_options_model.h
	${AVIS_SRC_DIR}/apps/workbench/ui/scene_tree_model.cpp
	${AVIS_SRC_DIR}/apps/workbench/ui/scene_tree_model.h
	${AVIS_SRC_DIR}/apps/workbench/ui/screenshot_controller.cpp
	${AVIS_SRC_DIR}/apps/workbench/ui/screenshot_controller.h
	${AVIS_SRC_DIR}/apps/workbench/ui/selection_model.cpp
	${AVIS_SRC_DIR}/apps/workbench/ui/selection_model.h
	${AVIS_SRC_DIR}/apps/workbench/ui/signal_plot_model.cpp
	${AVIS_SRC_DIR}/apps/workbench/ui/signal_plot_model.h
	${AVIS_SRC_DIR}/apps/workbench/ui/timeline_model.cpp
	${AVIS_SRC_DIR}/apps/workbench/ui/timeline_model.h
)

# The Workbench's readers (the configuration the store writes, the shader loading step the error reporter names) are
# sources of the application, compiled here too
get_property(AVIS_WORKBENCH_READER_SOURCES GLOBAL PROPERTY AVIS_WORKBENCH_READER_SOURCES)
target_sources(AVIS_WORKBENCH_UI_TESTS PRIVATE ${AVIS_WORKBENCH_READER_SOURCES})

# The Workbench's Qt-side blit shaders, under the same resource paths as in the application
set(AVIS_WORKBENCH_QT_SHADER_DIRECTORY "${AVIS_SRC_DIR}/data/shaders/workbench/qt")
qt6_add_shaders(AVIS_WORKBENCH_UI_TESTS "ui_test_shaders"
	HLSL 61
	NOGLSL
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

target_compile_features(AVIS_WORKBENCH_UI_TESTS
	PUBLIC cxx_std_${AVIS_REQUIRED_CXX_STANDARD})

set_target_properties(AVIS_WORKBENCH_UI_TESTS
	PROPERTIES
		OUTPUT_NAME "avis_workbench_ui_tests"
		WIN32_EXECUTABLE FALSE # qt_add_executable makes a GUI program; the test output goes to the console

		RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin"
		ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"
		LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib"

		CXX_STANDARD_REQUIRED ON
		CXX_EXTENSIONS OFF)

target_link_libraries(AVIS_WORKBENCH_UI_TESTS
	PRIVATE
		AVIS_LIB
		AVIS_WORKBENCH_RENDERING # the shared frame ring; its include root gives "ui/..." too
		AVIS_WORKBENCH_SIMULATION # the commands the selection model sends

		Qt6::Gui
		Qt6::GuiPrivate # rhi/qrhi.h
		Qt6::Quick
		Qt6::Test
		AVIS_SHADER_LOADING # the readers, with apps/shared/
		AVIS_YAML_READING
		yaml-cpp::yaml-cpp

		d3d12)

# The shared test helpers, as "helpers/<file>.h"
target_include_directories(AVIS_WORKBENCH_UI_TESTS
	PRIVATE
		${CMAKE_CURRENT_SOURCE_DIR}/..)

# The run editor's tests open copies of the run-file fixtures (docs/tasks/15-scenario.md §15.3)
target_compile_definitions(AVIS_WORKBENCH_UI_TESTS
	PRIVATE
		AVIS_TEST_RUNS_DIRECTORY="${CMAKE_CURRENT_SOURCE_DIR}/../data/runs"
		AVIS_WORKBENCH_QML_DIRECTORY="${AVIS_SRC_DIR}/apps/workbench/qml") # the panels' QML, loaded by 12.26's test

qt_deploy_windows(AVIS_WORKBENCH_UI_TESTS ${CMAKE_CURRENT_SOURCE_DIR})

add_test(NAME "Avis Workbench UI Tests" COMMAND AVIS_WORKBENCH_UI_TESTS)
