#ifndef AVIS_VISUALIZER_UI_RENDER_OPTIONS_MODEL_H
#define AVIS_VISUALIZER_UI_RENDER_OPTIONS_MODEL_H

// The Render menu's settings (docs/design/12-visualizer.md §6): AO, TAA and shadows on or off, the tonemapper and the
// exposure. They're render settings in the frame loop's latest-value block (12 §4.1), not presentation commands: each
// change sends the whole rendering::render_options, which the next frame applies, and no snapshot is needed. They start
// from visualizer.yaml's `render` section, and apply_to() gives the section back with them (12 §8): ao.enabled,
// taa.enabled, shadows.enabled, tonemapper and exposure. GUI thread only.

#include "rendering/frame_loop.h"

#include <QObject>

#include <functional>

namespace avis::visualizer::ui
{
    class render_options_model final : public QObject
    {
        Q_OBJECT
        // GTAO (11 §8): off is an intensity of 0, which leaves its passes out; on restores the configured intensity
        Q_PROPERTY(bool ambientOcclusion READ ambient_occlusion WRITE set_ambient_occlusion NOTIFY options_changed)
        Q_PROPERTY(bool taa READ taa WRITE set_taa NOTIFY options_changed)
        Q_PROPERTY(bool shadows READ shadows WRITE set_shadows NOTIFY options_changed)
        // tonemap_operator: 0 ACES, 1 AgX
        Q_PROPERTY(int tonemapper READ tonemapper WRITE set_tonemapper NOTIFY options_changed)
        // exposure_mode::automatic, or a manual EV100
        Q_PROPERTY(bool automaticExposure READ automatic_exposure WRITE set_automatic_exposure NOTIFY options_changed)
        Q_PROPERTY(double ev100 READ ev100 WRITE set_ev100 NOTIFY options_changed)

    public:
        // The manual EV100's range in the Exposure dialog
        static constexpr double minimum_ev100 = -6.0;
        static constexpr double maximum_ev100 = 20.0;

        // Starts from render_options::from_settings(settings), which the frame loop starts with; `send` gets every
        // change
        render_options_model(
            const rendering::render_settings& settings,
            std::function<void(const rendering::render_options&)> send,
            QObject* parent = nullptr);

        // What was sent last
        const rendering::render_options& options() const noexcept
        {
            return options_;
        }

        // `settings` with the menu's choices; the AO intensity stays the configured one
        void apply_to(rendering::render_settings& settings) const;

        bool ambient_occlusion() const noexcept
        {
            return options_.ao.intensity > 0.0f;
        }

        void set_ambient_occlusion(bool enabled);

        bool taa() const noexcept
        {
            return options_.taa;
        }

        void set_taa(bool enabled);

        bool shadows() const noexcept
        {
            return options_.shadows;
        }

        void set_shadows(bool enabled);

        int tonemapper() const noexcept
        {
            return static_cast<int>(options_.tonemapper);
        }

        void set_tonemapper(int tonemapper);

        bool automatic_exposure() const noexcept
        {
            return options_.exposure.mode == rendering::exposure_mode::automatic;
        }

        void set_automatic_exposure(bool automatic);

        double ev100() const noexcept
        {
            return options_.exposure.ev100;
        }

        void set_ev100(double ev100);

    Q_SIGNALS:
        void options_changed();

    private:
        void send();

        rendering::render_options options_;
        float ao_intensity_; // the configured one, or 1 when it's 0 (render.ao.intensity)
        std::function<void(const rendering::render_options&)> send_;
    };
} // namespace avis::visualizer::ui

#endif
