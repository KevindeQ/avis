// AVIS_WORKBENCH_UI_TESTS (docs/tasks/12-workbench.md): the Workbench's Qt Test classes in one executable. The
// arguments go to each class, so -functions, a function name or -o work as with a single Qt Test. `-class <name>`,
// taken out first, runs only that class (each class rewrites the -o file, so this is how to read one class's output).

#include "ui_tests.h"

#include <QGuiApplication>
#include <QTest>

#include <cstring>
#include <memory>
#include <vector>

int main(int argc, char* argv[])
{
    QGuiApplication application{ argc, argv };

    // -class <name>: only the class named so (its Qt Test name, "log_model_test")
    const char* only = nullptr;
    std::vector<char*> arguments;
    for (int index = 0; index < argc; ++index)
    {
        if (std::strcmp(argv[index], "-class") == 0 && index + 1 < argc)
        {
            only = argv[++index];
        }
        else
        {
            arguments.push_back(argv[index]);
        }
    }

    int status = 0;
    for (const auto make_test : { &avis::workbench_ui_tests::make_qt_interop_test,
                                  &avis::workbench_ui_tests::make_viewport_renderer_test,
                                  &avis::workbench_ui_tests::make_selection_model_test,
                                  &avis::workbench_ui_tests::make_log_model_test,
                                  &avis::workbench_ui_tests::make_scene_tree_model_test,
                                  &avis::workbench_ui_tests::make_inspector_model_test,
                                  &avis::workbench_ui_tests::make_render_debug_model_test,
                                  &avis::workbench_ui_tests::make_screenshot_controller_test,
                                  &avis::workbench_ui_tests::make_error_presentation_test,
                                  &avis::workbench_ui_tests::make_connection_model_test,
                                  &avis::workbench_ui_tests::make_run_history_models_test,
                                  &avis::workbench_ui_tests::make_layer_model_test,
                                  &avis::workbench_ui_tests::make_run_commands_test,
                                  &avis::workbench_ui_tests::make_process_panels_test })
    {
        const std::unique_ptr<QObject> test = make_test();
        const char* const name = test->metaObject()->className();
        const char* const scope = std::strrchr(name, ':'); // the classes are in anonymous namespaces
        if (only != nullptr && std::strcmp(scope != nullptr ? scope + 1 : name, only) != 0)
        {
            continue;
        }
        status |= QTest::qExec(test.get(), static_cast<int>(arguments.size()), arguments.data());
    }
    return status;
}
