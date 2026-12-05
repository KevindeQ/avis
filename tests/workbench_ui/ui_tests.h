#ifndef AVIS_TESTS_WORKBENCH_UI_UI_TESTS_H
#define AVIS_TESTS_WORKBENCH_UI_UI_TESTS_H

// The Qt Test classes of AVIS_WORKBENCH_UI_TESTS (docs/tasks/12-workbench.md), run one after another by main.cpp

#include <QObject>

#include <memory>

namespace avis::workbench_ui_tests
{
    // 12.2: afterFrameEnd's timing and createFrom on a shared texture, on Qt's D3D12 device
    std::unique_ptr<QObject> make_qt_interop_test();

    // 12.5: ui::viewport_item and its renderer, fed by the shared frame ring
    std::unique_ptr<QObject> make_viewport_renderer_test();

    // 12.13: ui::selection_model
    std::unique_ptr<QObject> make_selection_model_test();

    // 12.13: ui::log_model, its filter and its sink
    std::unique_ptr<QObject> make_log_model_test();

    // 12.14: ui::scene_tree_model and its search filter
    std::unique_ptr<QObject> make_scene_tree_model_test();

    // 12.14: ui::inspector_model
    std::unique_ptr<QObject> make_inspector_model_test();

    // 12.15: ui::render_debug_model and ui::render_options_model
    std::unique_ptr<QObject> make_render_debug_model_test();

    // 12.15: ui::screenshot_controller
    std::unique_ptr<QObject> make_screenshot_controller_test();

    // 12.16: ui::error_reporter, the fatal dialog's text and ui::configuration_store
    std::unique_ptr<QObject> make_error_presentation_test();

    // 12.18: ui::connection_model
    std::unique_ptr<QObject> make_connection_model_test();

    // 12.22: ui::timeline_model, ui::signal_plot_model and the log's step filter
    std::unique_ptr<QObject> make_run_history_models_test();

    // 12.23: ui::layer_model
    std::unique_ptr<QObject> make_layer_model_test();

    // 12.25: ui::run_editor_model, its undo commands and the run file model
    std::unique_ptr<QObject> make_run_commands_test();

    // 12.26: ui::process_panels, the World and host panels' models
    std::unique_ptr<QObject> make_process_panels_test();
} // namespace avis::workbench_ui_tests

#endif
