#ifndef AVIS_SIMULATION_DETAIL_RUN_LOAD_SENDER_H
#define AVIS_SIMULATION_DETAIL_RUN_LOAD_SENDER_H

// The sender behind load_run (docs/tasks/15-scenario.md §15.3). It reads in three rounds (the scenario; the world
// setup and the host setups; the meshes), since each round's paths come from the files of the one before, and parses
// on the parallel scheduler between rounds. The number of reads is only known at runtime and D-66 rules out a
// type-erased sender, so it follows load_shader_library's pattern; its state is in lib/avis/simulation/run_load.cpp.
// Free of yaml-cpp and asio.

#include "avis/detail/receiver_stop_callback.h"
#include "avis/error.h"
#include "avis/simulation/load_result.h"

#include <stdexec/execution.hpp>

#include <filesystem>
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
        class run_load_sender;
    } // namespace detail

    detail::run_load_sender load_run(io::io_context& context, std::filesystem::path scenario_path);

    namespace detail
    {
        struct run_load_core;

        // Non-template part of a load_run operation
        class run_load_operation
        {
        public:
            // Called once, on an IO thread or a parallel worker (or inline in begin() for an error found at once)
            virtual void complete(result<run_files> outcome) noexcept = 0;
            virtual void complete_stopped() noexcept = 0;

        protected:
            run_load_operation(io::io_context& context, std::filesystem::path scenario_path);
            ~run_load_operation();
            run_load_operation(const run_load_operation&) = delete;
            run_load_operation& operator=(const run_load_operation&) = delete;

            // Starts the first read. The operation may complete (and be destroyed) before begin() returns.
            void begin() noexcept;

            // From the stop callback, on any thread: stops the outstanding reads; the load then completes with
            // set_stopped
            void request_stop() noexcept;

        private:
            std::unique_ptr<run_load_core> core_;
        };

        template<class Receiver>
        class run_load_operation_state final : public run_load_operation
        {
        public:
            using operation_state_concept = stdexec::operation_state_tag;

            run_load_operation_state(Receiver receiver, io::io_context& context, std::filesystem::path scenario_path) :
                run_load_operation{ context, std::move(scenario_path) },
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
                run_load_operation_state* self;

                void operator()() const noexcept
                {
                    self->request_stop();
                }
            };

            using stop_callback = avis::detail::receiver_stop_callback<Receiver, stop_function>;

            Receiver receiver_;
            stop_callback stop_callback_;
        };

        // Completes with set_value(run_files), set_error(avis::error) or set_stopped(). Single-shot.
        class run_load_sender
        {
        public:
            using sender_concept = stdexec::sender_tag;
            using completion_signatures = stdexec::completion_signatures<
                stdexec::set_value_t(run_files),
                stdexec::set_error_t(avis::error),
                stdexec::set_stopped_t()>;

            template<stdexec::receiver Receiver>
            auto connect(Receiver receiver) && -> run_load_operation_state<Receiver>
            {
                return { std::move(receiver), *context_, std::move(scenario_path_) };
            }

        private:
            friend run_load_sender simulation::load_run(io::io_context& context, std::filesystem::path scenario_path);

            run_load_sender(io::io_context& context, std::filesystem::path scenario_path) :
                context_{ &context },
                scenario_path_{ std::move(scenario_path) }
            {}

            io::io_context* context_;
            std::filesystem::path scenario_path_;
        };
    } // namespace detail

    using detail::run_load_sender;
} // namespace avis::simulation

#endif
