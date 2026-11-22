#ifndef AVIS_SIMULATION_DETAIL_RUN_WRITE_SENDER_H
#define AVIS_SIMULATION_DETAIL_RUN_WRITE_SENDER_H

// The sender behind save_run, export_run and write_run (docs/tasks/15-scenario.md §15.6). It writes a plan's files one
// after the other with the IO layer's atomic replace, so the scenario is written only once every file it pins is. The
// number of writes is only known at runtime and D-66 rules out a type-erased sender, so it follows load_run's pattern;
// its state is in lib/avis/simulation/run_save.cpp. Free of yaml-cpp and asio.

#include "avis/detail/receiver_stop_callback.h"
#include "avis/error.h"
#include "avis/simulation/run_write_plan.h"

#include <stdexec/execution.hpp>

#include <memory>
#include <utility>

namespace avis::io
{
    class io_context;
} // namespace avis::io

namespace avis::simulation
{
    namespace detail
    {
        class run_write_sender;

        // Makes the sender of a plan, or of the error that stopped the plan from being made
        run_write_sender make_run_write_sender(io::io_context& context, result<run_write_plan> plan);

        struct run_write_core;

        // Non-template part of a write operation
        class run_write_operation
        {
        public:
            // Called once, on a parallel worker or an IO thread (or inline in begin())
            virtual void complete(result<run_files> outcome) noexcept = 0;
            virtual void complete_stopped() noexcept = 0;

        protected:
            run_write_operation(io::io_context& context, result<run_write_plan> plan);
            ~run_write_operation();
            run_write_operation(const run_write_operation&) = delete;
            run_write_operation& operator=(const run_write_operation&) = delete;

            // Creates the directories and starts the first write. The operation may complete (and be destroyed)
            // before begin() returns.
            void begin() noexcept;

            // From the stop callback, on any thread: no further write starts, and the operation completes with
            // set_stopped once the outstanding one has
            void request_stop() noexcept;

        private:
            std::unique_ptr<run_write_core> core_;
        };

        template<class Receiver>
        class run_write_operation_state final : public run_write_operation
        {
        public:
            using operation_state_concept = stdexec::operation_state_tag;

            run_write_operation_state(Receiver receiver, io::io_context& context, result<run_write_plan> plan) :
                run_write_operation{ context, std::move(plan) },
                receiver_{ std::move(receiver) }
            {}

            void start() & noexcept
            {
                if (stop_callback::stop_requested(receiver_))
                {
                    stdexec::set_stopped(std::move(receiver_));
                    return;
                }
                stop_callback_.install(receiver_, stop_function{ this });
                begin();
            }

            void complete(result<run_files> outcome) noexcept override
            {
                stop_callback_.reset();
                if (outcome)
                {
                    stdexec::set_value(std::move(receiver_), std::move(*outcome));
                }
                else
                {
                    stdexec::set_error(std::move(receiver_), std::move(outcome.error()));
                }
            }

            void complete_stopped() noexcept override
            {
                stop_callback_.reset();
                stdexec::set_stopped(std::move(receiver_));
            }

        private:
            struct stop_function
            {
                run_write_operation_state* self;

                void operator()() const noexcept
                {
                    self->request_stop();
                }
            };

            using stop_callback = avis::detail::receiver_stop_callback<Receiver, stop_function>;

            Receiver receiver_;
            stop_callback stop_callback_;
        };

        // Completes with set_value(run_files) (the plan's result), set_error(avis::error) or set_stopped().
        // Single-shot.
        class run_write_sender
        {
        public:
            using sender_concept = stdexec::sender_tag;
            using completion_signatures = stdexec::completion_signatures<
                stdexec::set_value_t(run_files),
                stdexec::set_error_t(avis::error),
                stdexec::set_stopped_t()>;

            template<stdexec::receiver Receiver>
            auto connect(Receiver receiver) && -> run_write_operation_state<Receiver>
            {
                return { std::move(receiver), *context_, std::move(plan_) };
            }

        private:
            friend run_write_sender make_run_write_sender(io::io_context& context, result<run_write_plan> plan);

            run_write_sender(io::io_context& context, result<run_write_plan> plan) :
                context_{ &context },
                plan_{ std::move(plan) }
            {}

            io::io_context* context_;
            result<run_write_plan> plan_;
        };
    } // namespace detail

    using detail::run_write_sender;
} // namespace avis::simulation

#endif
