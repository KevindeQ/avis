#ifndef AVIS_DRIVER_HOST_MODEL_LIBRARY_DELAYED_H
#define AVIS_DRIVER_HOST_MODEL_LIBRARY_DELAYED_H

// The actuation delay (docs/design/05a-driver-host.md §5.3, D-240): a decision taken in observe k takes effect in the
// motion from t_{k+d}, so in advance k+d+1. A model pushes a decision in every observe and moves by current() in
// advance.

#include <cstddef>
#include <cstdint>
#include <utility>
#include <vector>

namespace avis::driver_host::model_library
{
    template<typename T>
    class delayed
    {
    public:
        // `initial` takes effect until the first decision does
        delayed(const std::uint32_t steps, T initial) : decisions_(std::size_t{ steps } + 1, std::move(initial)) {}

        // This step's decision
        void push(T decision)
        {
            newest_ = (newest_ + 1) % decisions_.size();
            decisions_[newest_] = std::move(decision);
        }

        // The decision that's in effect: the one pushed `steps` pushes before the last
        T current() const
        {
            return decisions_[(newest_ + 1) % decisions_.size()];
        }

        // As new
        void reset(T initial)
        {
            decisions_.assign(decisions_.size(), std::move(initial));
        }

    private:
        std::vector<T> decisions_; // a ring
        std::size_t newest_ = 0;
    };
} // namespace avis::driver_host::model_library

#endif
