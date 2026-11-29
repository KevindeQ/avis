#include "world/requests/capture_requests.h"

#include <format>
#include <future>

namespace avis::world
{
    namespace
    {
        namespace wh = network::protocol::world_host;
        namespace keys = network::keys;

        std::vector<std::byte> bytes_of(const network::message_buffer& frame)
        {
            const std::span<const std::byte> bytes = frame.span();
            return { bytes.begin(), bytes.end() };
        }
    } // namespace

    std::string capture_store::keep(
        std::shared_ptr<const loaded_run> run,
        std::vector<std::byte> sample,
        std::optional<std::vector<std::byte>> recorded)
    {
        const std::scoped_lock lock{ mutex_ };
        id_ = std::format("capture-{}", ++count_);
        run_ = run;
        sample_ = std::move(sample);
        recorded_ = std::move(recorded);
        return id_;
    }

    std::vector<std::byte> capture_store::find(
        const loaded_run* const run, const std::string_view capture_id, const keys::capture_part part)
    {
        const std::scoped_lock lock{ mutex_ };
        if (run_.lock().get() != run || run == nullptr)
        {
            sample_ = {};
            recorded_.reset();
            return {};
        }
        if (capture_id != id_)
        {
            return {};
        }
        return part == keys::capture_part::sample ? sample_ : recorded_.value_or(std::vector<std::byte>{});
    }

    wh::capture_reply capture_handler::reply_to(const wh::capture_request& request)
    {
        const std::shared_ptr<const run_view> view = access_.view();
        if (!view)
        {
            return declined<wh::capture_reply>(wh::request_status::invalid_request, {}, "no run is loaded");
        }
        auto promise = std::make_shared<std::promise<capture_outcome>>();
        std::future<capture_outcome> captured = promise->get_future();
        access_.capture(
            request, [done = std::move(promise)](capture_outcome outcome) { done->set_value(std::move(outcome)); });
        capture_outcome outcome;
        try
        {
            outcome = captured.get();
        }
        catch (const std::future_error&)
        {
            return declined<wh::capture_reply>(wh::request_status::failed, {}, "the World is stopping");
        }
        wh::capture_reply reply;
        reply.status = outcome.status;
        reply.diagnostics = std::move(outcome.diagnostics);
        if (outcome.status != wh::request_status::ok || !outcome.sample)
        {
            return reply;
        }
        reply.header = outcome.sample->header;
        reply.capture_id = store_.keep(
            view->run,
            bytes_of(outcome.sample->frame),
            outcome.recorded ? std::optional{ bytes_of(outcome.recorded->frame) } : std::nullopt);
        const auto key = [&](const keys::capture_part part)
        { return keys::capture_payload(view->session_id, world_id_, reply.capture_id, part).value_or(std::string{}); };
        reply.sample_key = key(keys::capture_part::sample);
        if (outcome.recorded)
        {
            reply.recorded_key = key(keys::capture_part::recorded);
        }
        return reply;
    }

    result<network::message_buffer> capture_payload_handler::answer(const request& raw)
    {
        const auto key = keys::parse_capture_payload(raw.key);
        if (!key)
        {
            return std::unexpected{ key.error() };
        }
        const auto view = access_.view();
        const std::vector<std::byte> frame = store_.find(view ? view->run.get() : nullptr, key->capture_id, key->part);
        if (frame.empty())
        {
            return std::unexpected{ make_error(
                generic_error_kind::invalid_configuration,
                std::format("the capture '{}' isn't kept any more", key->capture_id)) };
        }
        return network::message_buffer::copy_of(frame);
    }
} // namespace avis::world
