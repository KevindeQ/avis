#ifndef AVIS_ANY_SENDER_OF_H
#define AVIS_ANY_SENDER_OF_H

// The type-erased form of avis::sender_of (docs/design/07-io-layer.md §4.1), for a sender a virtual function returns
// (the Workbench's endpoints, 12 §6.2). Move-only. Erasing a sender allocates, and so does connecting it. Of the
// receiver's environment only the stop token gets through, so a stop request reaches the erased operation.
//
// Not stdexec's exec::any_sender: the environment of its erased receiver is a reference to an abstract type, which the
// let_* algorithms copy, so a pipeline with one can't be erased.

#include "avis/detail/receiver_stop_callback.h"
#include "avis/error.h"
#include "avis/sender_of.h"

#include <stdexec/execution.hpp>

#include <concepts>
#include <memory>
#include <optional>
#include <type_traits>
#include <utility>

namespace avis
{
    namespace detail
    {
        // Where an erased operation completes
        template<typename... Values>
        class erased_target
        {
        public:
            virtual void complete_value(Values&&... values) noexcept = 0;
            virtual void complete_error(error&& failure) noexcept = 0;
            virtual void complete_stopped() noexcept = 0;

            stdexec::inplace_stop_token stop_token;

        protected:
            erased_target() = default;
            ~erased_target() = default;
            erased_target(const erased_target&) = delete;
            erased_target& operator=(const erased_target&) = delete;
        };

        template<typename... Values>
        struct erased_receiver
        {
            using receiver_concept = stdexec::receiver_tag;

            void set_value(Values... values) noexcept
            {
                target->complete_value(std::move(values)...);
            }

            void set_error(error failure) noexcept
            {
                target->complete_error(std::move(failure));
            }

            void set_stopped() noexcept
            {
                target->complete_stopped();
            }

            auto get_env() const noexcept
            {
                return stdexec::prop{ stdexec::get_stop_token, target->stop_token };
            }

            erased_target<Values...>* target;
        };

        struct erased_operation
        {
            virtual ~erased_operation() = default;
            virtual void start() noexcept = 0;
        };

        template<typename Sender, typename... Values>
        struct erased_operation_of final : erased_operation
        {
            erased_operation_of(Sender&& sender, erased_target<Values...>& target) :
                operation{ stdexec::connect(std::move(sender), erased_receiver<Values...>{ &target }) }
            {}

            void start() noexcept override
            {
                stdexec::start(operation);
            }

            stdexec::connect_result_t<Sender, erased_receiver<Values...>> operation;
        };

        template<typename... Values>
        struct erased_sender
        {
            virtual ~erased_sender() = default;
            virtual std::unique_ptr<erased_operation> connect(erased_target<Values...>& target) && = 0;
        };

        template<typename Sender, typename... Values>
        struct erased_sender_of final : erased_sender<Values...>
        {
            explicit erased_sender_of(Sender&& sender_in) : sender{ std::move(sender_in) } {}

            std::unique_ptr<erased_operation> connect(erased_target<Values...>& target) && override
            {
                return std::make_unique<erased_operation_of<Sender, Values...>>(std::move(sender), target);
            }

            Sender sender;
        };

        template<typename Receiver, typename... Values>
        class any_operation_state final : private erased_target<Values...>
        {
        public:
            using operation_state_concept = stdexec::operation_state_tag;

            any_operation_state(Receiver receiver, erased_sender<Values...>& sender) : receiver_{ std::move(receiver) }
            {
                if constexpr (passes_token)
                {
                    this->stop_token = stdexec::get_stop_token(stdexec::get_env(receiver_));
                }
                else if constexpr (stop_callback::stoppable)
                {
                    this->stop_token = stop_source_.get_token();
                }
                operation_ = std::move(sender).connect(*this);
            }

            any_operation_state(any_operation_state&&) = delete;

            void start() & noexcept
            {
                if constexpr (!passes_token)
                {
                    stop_callback_.install(receiver_, request_stop{ &stop_source_ });
                }
                operation_->start();
            }

        private:
            struct request_stop
            {
                stdexec::inplace_stop_source* source;

                void operator()() const noexcept
                {
                    source->request_stop();
                }
            };

            using stop_callback = receiver_stop_callback<Receiver, request_stop>;
            static constexpr bool passes_token =
                std::same_as<typename stop_callback::stop_token_type, stdexec::inplace_stop_token>;

            void complete_value(Values&&... values) noexcept override
            {
                stop_callback_.reset();
                stdexec::set_value(std::move(receiver_), std::move(values)...);
            }

            void complete_error(error&& failure) noexcept override
            {
                stop_callback_.reset();
                stdexec::set_error(std::move(receiver_), std::move(failure));
            }

            void complete_stopped() noexcept override
            {
                stop_callback_.reset();
                stdexec::set_stopped(std::move(receiver_));
            }

            Receiver receiver_;
            stdexec::inplace_stop_source stop_source_; // for a receiver whose token is of another type
            stop_callback stop_callback_;
            std::unique_ptr<erased_operation> operation_;
        };
    } // namespace detail

    template<typename... Values>
    class any_sender_of
    {
    public:
        using sender_concept = stdexec::sender_tag;
        using completion_signatures = completions<Values...>;

        // Any sender that completes with some of completions<Values...>
        template<typename Sender>
            requires(!std::same_as<std::remove_cvref_t<Sender>, any_sender_of>) && stdexec::sender<Sender> &&
                    (!std::is_lvalue_reference_v<Sender>)
        any_sender_of(Sender&& sender) :
            sender_{ std::make_unique<detail::erased_sender_of<Sender, Values...>>(std::move(sender)) }
        {}

        template<stdexec::receiver Receiver>
        auto connect(Receiver receiver) && -> detail::any_operation_state<Receiver, Values...>
        {
            // The operation keeps nothing of the erased sender, which goes with this object
            return { std::move(receiver), *sender_ };
        }

    private:
        std::unique_ptr<detail::erased_sender<Values...>> sender_;
    };

    static_assert(sender_of<any_sender_of<>>);
    static_assert(sender_of<any_sender_of<int>, int>);
} // namespace avis

#endif
