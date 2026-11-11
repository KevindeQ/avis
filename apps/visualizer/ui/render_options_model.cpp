#include "ui/render_options_model.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace avis::visualizer::ui
{
    render_options_model::render_options_model(
        const rendering::render_settings& settings,
        std::function<void(const rendering::render_options&)> send,
        QObject* const parent) :
        QObject(parent),
        options_{ rendering::render_options::from_settings(settings) },
        ao_intensity_{ settings.ao.intensity > 0.0f ? settings.ao.intensity : 1.0f },
        send_{ std::move(send) }
    {}

    void render_options_model::apply_to(rendering::render_settings& settings) const
    {
        settings.ao.enabled = ambient_occlusion();
        settings.taa.enabled = options_.taa;
        settings.shadows.enabled = options_.shadows;
        settings.tonemapper = options_.tonemapper;
        settings.exposure = options_.exposure;
    }

    void render_options_model::send()
    {
        if (send_)
        {
            send_(options_);
        }
        Q_EMIT options_changed();
    }

    void render_options_model::set_ambient_occlusion(const bool enabled)
    {
        if (enabled == ambient_occlusion())
        {
            return;
        }
        options_.ao.enabled = enabled;
        options_.ao.intensity = enabled ? ao_intensity_ : 0.0f;
        send();
    }

    void render_options_model::set_taa(const bool enabled)
    {
        if (enabled == options_.taa)
        {
            return;
        }
        options_.taa = enabled;
        send();
    }

    void render_options_model::set_shadows(const bool enabled)
    {
        if (enabled == options_.shadows)
        {
            return;
        }
        options_.shadows = enabled;
        send();
    }

    void render_options_model::set_tonemapper(const int tonemapper)
    {
        if (tonemapper < 0 || tonemapper > static_cast<int>(rendering::tonemap_operator::agx) ||
            tonemapper == this->tonemapper())
        {
            return;
        }
        options_.tonemapper = static_cast<rendering::tonemap_operator>(tonemapper);
        send();
    }

    void render_options_model::set_automatic_exposure(const bool automatic)
    {
        if (automatic == automatic_exposure())
        {
            return;
        }
        options_.exposure.mode = automatic ? rendering::exposure_mode::automatic : rendering::exposure_mode::manual;
        send();
    }

    void render_options_model::set_ev100(const double ev100)
    {
        if (!std::isfinite(ev100))
        {
            return;
        }
        const auto clamped = static_cast<float>(std::clamp(ev100, minimum_ev100, maximum_ev100));
        if (clamped == options_.exposure.ev100)
        {
            return;
        }
        options_.exposure.ev100 = clamped;
        send();
    }
} // namespace avis::visualizer::ui
