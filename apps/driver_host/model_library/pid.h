#ifndef AVIS_DRIVER_HOST_MODEL_LIBRARY_PID_H
#define AVIS_DRIVER_HOST_MODEL_LIBRARY_PID_H

// A PID controller with a limited output (docs/design/05a-driver-host.md §5.4).

#include <limits>

namespace avis::driver_host::model_library
{
    struct pid_parameters
    {
        double kp = 0.0;
        double ki = 0.0; // 1/s
        double kd = 0.0; // s
        double minimum = -std::numeric_limits<double>::infinity(); // of the output
        double maximum = std::numeric_limits<double>::infinity();
    };

    class pid
    {
    public:
        explicit pid(const pid_parameters& parameters) noexcept : parameters_{ parameters } {}

        // The output for an error (target − actual) that has held for `seconds` since the last call. The error isn't
        // integrated while that would drive a limited output further past its limit. The first call has no derivative;
        // nor has one without time, which integrates nothing either.
        double update(double error, double seconds) noexcept;

        void reset() noexcept;

    private:
        pid_parameters parameters_;
        double integral_ = 0.0; // of ki × error
        double last_error_ = 0.0;
        bool has_last_ = false;
    };
} // namespace avis::driver_host::model_library

#endif
