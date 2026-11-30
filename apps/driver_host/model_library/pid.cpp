#include "driver_host/model_library/pid.h"

#include <algorithm>

namespace avis::driver_host::model_library
{
    double pid::update(const double error, const double seconds) noexcept
    {
        const bool timed = seconds > 0.0;
        const double derivative = timed && has_last_ ? (error - last_error_) / seconds : 0.0;
        last_error_ = error;
        has_last_ = true;

        const double direct = parameters_.kp * error + parameters_.kd * derivative;
        const double growth = timed ? parameters_.ki * error * seconds : 0.0;
        const double output = direct + integral_ + growth;
        const bool winds_up =
            (output > parameters_.maximum && growth > 0.0) || (output < parameters_.minimum && growth < 0.0);
        if (!winds_up)
        {
            integral_ += growth;
        }
        return std::clamp(direct + integral_, parameters_.minimum, parameters_.maximum);
    }

    void pid::reset() noexcept
    {
        integral_ = 0.0;
        last_error_ = 0.0;
        has_last_ = false;
    }
} // namespace avis::driver_host::model_library
