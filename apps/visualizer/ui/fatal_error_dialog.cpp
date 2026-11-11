#include "ui/fatal_error_dialog.h"

#include <QWindow>

// MessageBoxW: user32 only
#ifndef NOMINMAX
#    define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#endif
#include <Windows.h>

namespace avis::visualizer::ui
{
    QString fatal_error_title(const fatal_error_kind kind)
    {
        switch (kind)
        {
        case fatal_error_kind::configuration:
            return QStringLiteral("The configuration could not be loaded");
        case fatal_error_kind::capability:
            return QStringLiteral("This computer can't run the Visualizer");
        case fatal_error_kind::shaders:
            return QStringLiteral("The renderer's shaders could not be loaded");
        case fatal_error_kind::device_lost:
            return QStringLiteral("The graphics device was lost");
        case fatal_error_kind::startup:
            break;
        }
        return QStringLiteral("The Visualizer could not start");
    }

    QString fatal_error_text(const fatal_error& error)
    {
        QString text = QString::fromStdString(error.message);
        if (!error.log_file.empty())
        {
            text += QStringLiteral("\n\nThe log has the details: ") + QString::fromStdWString(error.log_file.wstring());
        }
        text += error.kind == fatal_error_kind::device_lost ? QStringLiteral("\n\nThe Visualizer will now close.") :
                                                              QStringLiteral("\n\nThe Visualizer will close.");
        return text;
    }

    void show_fatal_error_dialog(const fatal_error& error, QWindow* const owner)
    {
        const QString title = fatal_error_title(error.kind);
        const QString text = fatal_error_text(error);
        HWND const parent = owner != nullptr ? reinterpret_cast<HWND>(owner->winId()) : nullptr;
        MessageBoxW(
            parent,
            reinterpret_cast<const wchar_t*>(text.utf16()),
            reinterpret_cast<const wchar_t*>(title.utf16()),
            MB_OK | MB_ICONERROR | (parent == nullptr ? MB_TASKMODAL : 0) | MB_SETFOREGROUND);
    }
} // namespace avis::visualizer::ui
