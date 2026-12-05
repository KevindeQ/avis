#ifndef AVIS_WORKBENCH_UI_COMMANDS_RUN_COMMANDS_H
#define AVIS_WORKBENCH_UI_COMMANDS_RUN_COMMANDS_H

// The run editor's undo commands (docs/design/04-scenario-and-dataset.md §2.7, 12 §6.1): every edit of the run is one
// QUndoCommand on the editor's one QUndoStack, across tabs.
//
// - setter_command<V>: one run_document setter. Each setter returns the previous value, so redo and undo both apply
//   the value the command holds and keep the one it replaced: the same setter undoes itself.
// - insert_command<V>: an add_* and its remove_* (or the reverse, for a removal): redo inserts, undo takes it out and
//   keeps it for the next redo.
//
// A setter that fails (editing outside `stopped`, a file that didn't parse) changes nothing: the command makes itself
// obsolete, so QUndoStack::push drops it, and the failure is passed to the `failed` callback. `applied` runs after
// every redo and undo that changed the run.

#include "avis/error.h"

#include <QString>
#include <QUndoCommand>

#include <cstddef>
#include <functional>
#include <utility>

namespace avis::workbench::ui::commands
{
    struct command_hooks
    {
        std::function<void()> applied; // the run changed
        std::function<void(const error&)> failed; // a setter refused; nothing changed
    };

    template<typename V>
    class setter_command final : public QUndoCommand
    {
    public:
        using setter = std::function<result<V>(V)>;

        setter_command(const QString& text, setter set, V value, command_hooks hooks) :
            QUndoCommand{ text },
            set_{ std::move(set) },
            value_{ std::move(value) },
            hooks_{ std::move(hooks) }
        {}

        void redo() override
        {
            swap();
        }

        void undo() override
        {
            swap();
        }

    private:
        void swap()
        {
            result<V> previous = set_(value_);
            if (!previous)
            {
                setObsolete(true);
                if (hooks_.failed)
                {
                    hooks_.failed(previous.error());
                }
                return;
            }
            value_ = std::move(*previous);
            if (hooks_.applied)
            {
                hooks_.applied();
            }
        }

        setter set_;
        V value_;
        command_hooks hooks_;
    };

    template<typename V>
    class insert_command final : public QUndoCommand
    {
    public:
        using add_function = std::function<result<void>(std::size_t, V)>;
        using remove_function = std::function<result<V>(std::size_t)>;

        // inserting: the command adds value at index (redo) and removes it (undo); otherwise the reverse, and value is
        // a placeholder until the first redo removes the element
        insert_command(
            const QString& text,
            add_function add,
            remove_function remove,
            const std::size_t index,
            V value,
            const bool inserting,
            command_hooks hooks) :
            QUndoCommand{ text },
            add_{ std::move(add) },
            remove_{ std::move(remove) },
            index_{ index },
            value_{ std::move(value) },
            inserting_{ inserting },
            hooks_{ std::move(hooks) }
        {}

        void redo() override
        {
            apply(inserting_);
        }

        void undo() override
        {
            apply(!inserting_);
        }

    private:
        void apply(const bool insert)
        {
            if (insert)
            {
                if (result<void> added = add_(index_, value_); !added)
                {
                    fail(added.error());
                    return;
                }
            }
            else
            {
                result<V> removed = remove_(index_);
                if (!removed)
                {
                    fail(removed.error());
                    return;
                }
                value_ = std::move(*removed);
            }
            if (hooks_.applied)
            {
                hooks_.applied();
            }
        }

        void fail(const error& failure)
        {
            setObsolete(true);
            if (hooks_.failed)
            {
                hooks_.failed(failure);
            }
        }

        add_function add_;
        remove_function remove_;
        std::size_t index_;
        V value_;
        bool inserting_;
        command_hooks hooks_;
    };
} // namespace avis::workbench::ui::commands

#endif
