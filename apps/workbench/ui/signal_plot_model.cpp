#include "ui/signal_plot_model.h"

#include "ui/entity_key.h"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <limits>

namespace avis::workbench::ui
{
    signal_plot_model::signal_plot_model(const simulation::run_history& history, QObject* const parent) :
        QObject(parent),
        history_{ history }
    {}

    void signal_plot_model::started(const std::vector<std::vector<std::string>>& plots)
    {
        if (!plots.empty())
        {
            plots_ = plots;
            Q_EMIT plots_changed();
        }
        signal_count_ = 0;
        current_step_ = -1;
        ++revision_;
        Q_EMIT signals_changed();
        Q_EMIT data_changed();
        Q_EMIT current_changed();
    }

    void signal_plot_model::appended()
    {
        if (history_.signals().size() != signal_count_)
        {
            signal_count_ = history_.signals().size();
            Q_EMIT signals_changed();
        }
        ++revision_;
        Q_EMIT data_changed();
    }

    void signal_plot_model::set_current_step(const qint64 step)
    {
        if (step != current_step_)
        {
            current_step_ = step;
            Q_EMIT current_changed();
        }
    }

    QStringList signal_plot_model::plotSignals(const int plot) const
    {
        QStringList names;
        if (plot >= 0 && static_cast<std::size_t>(plot) < plots_.size())
        {
            for (const std::string& name : plots_[static_cast<std::size_t>(plot)])
            {
                names.append(QString::fromStdString(name));
            }
        }
        return names;
    }

    void signal_plot_model::addPlot(const QStringList& names)
    {
        std::vector<std::string> plot;
        for (const QString& name : names)
        {
            std::string text = name.toStdString();
            if (!text.empty() && std::ranges::find(plot, text) == plot.end())
            {
                plot.push_back(std::move(text));
            }
        }
        plots_.push_back(std::move(plot));
        Q_EMIT plots_changed();
    }

    void signal_plot_model::removePlot(const int plot)
    {
        if (plot < 0 || static_cast<std::size_t>(plot) >= plots_.size())
        {
            return;
        }
        plots_.erase(plots_.begin() + plot);
        Q_EMIT plots_changed();
    }

    void signal_plot_model::addSignal(const int plot, const QString& name)
    {
        if (plot < 0 || static_cast<std::size_t>(plot) >= plots_.size() || name.isEmpty())
        {
            return;
        }
        std::vector<std::string>& names = plots_[static_cast<std::size_t>(plot)];
        std::string text = name.toStdString();
        if (std::ranges::find(names, text) != names.end())
        {
            return;
        }
        names.push_back(std::move(text));
        Q_EMIT plots_changed();
    }

    void signal_plot_model::removeSignal(const int plot, const QString& name)
    {
        if (plot < 0 || static_cast<std::size_t>(plot) >= plots_.size())
        {
            return;
        }
        std::vector<std::string>& names = plots_[static_cast<std::size_t>(plot)];
        if (std::erase(names, name.toStdString()) > 0)
        {
            Q_EMIT plots_changed();
        }
    }

    bool signal_plot_model::plotProperty(const QString& entity, const QString& key)
    {
        const simulation::run_history::signal* const found =
            history_.find_property(entity_from_key(entity), key.toStdString());
        if (found == nullptr)
        {
            return false;
        }
        plots_.push_back({ found->name });
        Q_EMIT plots_changed();
        Q_EMIT plot_requested(static_cast<int>(plots_.size()) - 1);
        return true;
    }

    QVariantMap signal_plot_model::series(const int plot, const int width) const
    {
        QVariantMap result;
        const double end = std::max(duration(), 1e-9);
        result.insert(QStringLiteral("duration"), duration());
        if (plot < 0 || static_cast<std::size_t>(plot) >= plots_.size())
        {
            result.insert(QStringLiteral("minimum"), 0.0);
            result.insert(QStringLiteral("maximum"), 1.0);
            result.insert(QStringLiteral("curves"), QVariantList{});
            return result;
        }

        const std::size_t buckets = static_cast<std::size_t>(std::max(width, 1));
        double minimum = std::numeric_limits<double>::infinity();
        double maximum = -std::numeric_limits<double>::infinity();
        QVariantList curves;
        const std::vector<std::string>& names = plots_[static_cast<std::size_t>(plot)];
        for (std::size_t curve = 0; curve < names.size(); ++curve)
        {
            QVariantMap entry;
            entry.insert(QStringLiteral("name"), QString::fromStdString(names[curve]));
            entry.insert(QStringLiteral("color"), color_of(curve));
            QVariantList points;
            const simulation::run_history::signal* const signal = history_.find(names[curve]);
            entry.insert(QStringLiteral("unit"), signal != nullptr ? QString::fromStdString(signal->unit) : QString{});
            if (signal != nullptr)
            {
                // The minimum and maximum per pixel, in the order they occur, so spikes survive
                std::size_t index = 0;
                const std::size_t count = signal->values.size();
                while (index < count)
                {
                    const double x = seconds_of(signal->steps[index]);
                    const auto bucket = static_cast<std::size_t>(
                        std::clamp(x / end * static_cast<double>(buckets), 0.0, static_cast<double>(buckets - 1)));
                    std::size_t low = index;
                    std::size_t high = index;
                    std::size_t next = index + 1;
                    while (next < count)
                    {
                        const auto next_bucket = static_cast<std::size_t>(std::clamp(
                            seconds_of(signal->steps[next]) / end * static_cast<double>(buckets),
                            0.0,
                            static_cast<double>(buckets - 1)));
                        if (next_bucket != bucket)
                        {
                            break;
                        }
                        low = signal->values[next] < signal->values[low] ? next : low;
                        high = signal->values[next] > signal->values[high] ? next : high;
                        ++next;
                    }
                    for (const std::size_t point : { std::min(low, high), std::max(low, high) })
                    {
                        const double value = signal->values[point];
                        if (!std::isfinite(value))
                        {
                            continue;
                        }
                        points.append(seconds_of(signal->steps[point]));
                        points.append(value);
                        minimum = std::min(minimum, value);
                        maximum = std::max(maximum, value);
                        if (low == high)
                        {
                            break;
                        }
                    }
                    index = next;
                }
            }
            entry.insert(QStringLiteral("points"), points);
            curves.append(entry);
        }
        if (!std::isfinite(minimum))
        {
            minimum = 0.0;
            maximum = 1.0;
        }
        else if (maximum - minimum < 1e-12)
        {
            const double pad = std::max(std::abs(minimum) * 0.1, 0.5);
            minimum -= pad;
            maximum += pad;
        }
        result.insert(QStringLiteral("minimum"), minimum);
        result.insert(QStringLiteral("maximum"), maximum);
        result.insert(QStringLiteral("curves"), curves);
        return result;
    }

    QString signal_plot_model::inspect(const int plot, const double seconds) const
    {
        if (plot < 0 || static_cast<std::size_t>(plot) >= plots_.size() || !history_.last_step())
        {
            return {};
        }
        const double delta = std::chrono::duration<double>(history_.delta_time()).count();
        const auto step = static_cast<avis::simulation::step_index>(
            std::clamp(std::llround(seconds / delta), 0LL, static_cast<long long>(*history_.last_step())));

        QStringList lines{ QStringLiteral("step %1 (%2 s)").arg(step).arg(seconds_of(step), 0, 'f', 2) };
        for (const std::string& name : plots_[static_cast<std::size_t>(plot)])
        {
            const simulation::run_history::signal* const signal = history_.find(name);
            const auto value = signal != nullptr ? history_.value_at(*signal, step) : std::nullopt;
            if (!value)
            {
                lines.append(QStringLiteral("%1: no value").arg(QString::fromStdString(name)));
                continue;
            }
            QString line = QStringLiteral("%1 = %2").arg(QString::fromStdString(name)).arg(value->second, 0, 'g', 6);
            if (!signal->unit.empty())
            {
                line += QStringLiteral(" %1").arg(QString::fromStdString(signal->unit));
            }
            if (value->first != step)
            {
                line += QStringLiteral(" (from step %1)").arg(value->first);
            }
            lines.append(line);
        }
        for (const simulation::history_marker& marker : history_.markers_at(step))
        {
            const std::string_view kind = avis::simulation::to_string(marker.marker.kind);
            lines.append(QStringLiteral("marker %1 (%2): %3")
                             .arg(
                                 QString::fromUtf8(kind.data(), static_cast<qsizetype>(kind.size())),
                                 QString::fromStdString(marker.source),
                                 QString::fromStdString(marker.marker.message)));
        }
        return lines.join(QLatin1Char('\n'));
    }

    QColor signal_plot_model::color_of(const std::size_t index)
    {
        static const QColor colors[] = {
            QColor{ 0x58, 0xa6, 0xff }, QColor{ 0xf7, 0x81, 0x66 }, QColor{ 0x3f, 0xb9, 0x50 },
            QColor{ 0xd2, 0xa8, 0xff }, QColor{ 0xe3, 0xb3, 0x41 }, QColor{ 0x39, 0xc5, 0xcf },
        };
        return colors[index % std::size(colors)];
    }

    QStringList signal_plot_model::signal_names() const
    {
        QStringList names;
        for (const simulation::run_history::signal& signal : history_.signals())
        {
            names.append(QString::fromStdString(signal.name));
        }
        names.sort();
        return names;
    }

    double signal_plot_model::duration() const
    {
        const auto last = history_.last_step();
        return last ? seconds_of(*last) : 0.0;
    }

    double signal_plot_model::current_time() const
    {
        return current_step_ >= 0 ? seconds_of(static_cast<avis::simulation::step_index>(current_step_)) : 0.0;
    }

    double signal_plot_model::seconds_of(const avis::simulation::step_index step) const
    {
        return std::chrono::duration<double>(avis::simulation::time_of_step(step, history_.delta_time())).count();
    }
} // namespace avis::workbench::ui
