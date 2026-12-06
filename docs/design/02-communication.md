# 02 — Communication & Lockstep

> This document fixes the **transport, discovery, session binding, framing, topology, protocol state machine and failure behaviour** between the Workbench and the two kinds of simulation process, the **World** and the **Driver Hosts**, and the **message catalogue** of those contracts. The World–host contract (the second lockstep hop, the sensor API, world services and privileged requests) has its own document, [02a](02a-world-host-protocol.md). Sources: [`idea-driver-elaborated.md`](../idea-driver-elaborated.md) §3, §4, §9, §10 and [`idea-driver-world-api.md`](../idea-driver-world-api.md) §6; decisions D-201 to D-246 and D-251 to D-272 ([99](99-decisions-and-open-questions.md)). Field lists can still grow through backward-compatible appends (§4).

## Code placement

| Feature | Namespace | CMake target | Location |
|---|---|---|---|
| Zenoh wrapper (`session`, `scout`, publishers, subscribers, queryables, liveliness, shared-memory buffers) | `avis::network` | `AVIS_LIB` | `include/avis/network/`, `lib/avis/network/` |
| Message framing and `serializer` | `avis::network` | `AVIS_LIB` | `include/avis/network/serializer.h`, `framing.h` |
| Message catalogue: shared types and the scene stream | `avis::network::protocol` | `AVIS_LIB` | `include/avis/network/protocol/` |
| Message catalogue: Workbench ↔ World, Workbench ↔ host | `avis::network::protocol::world`, `avis::network::protocol::host` | `AVIS_LIB` | `include/avis/network/protocol/world/`, `…/protocol/host/` |
| Message catalogue: World ↔ host ([02a](02a-world-host-protocol.md)) | `avis::network::protocol::world_host` | `AVIS_LIB` | `include/avis/network/protocol/world_host/` |
| Discovery (scouting, `describe` of Worlds and hosts) and binding | `avis::workbench` | `AVIS_WORKBENCH` | `apps/workbench/simulation/discovery.*` |
| Lockstep coordinator (Workbench side) | `avis::workbench` | `AVIS_WORKBENCH` | `apps/workbench/simulation/lockstep_coordinator.*` |
| Scene stream receiver (staging per source and step, completeness check) | `avis::workbench` | `AVIS_WORKBENCH` | `apps/workbench/simulation/scene_stream.*` |
| World service / state machine | `avis::world` | `AVIS_WORLD` | `apps/world/world_service.*` ([05](05-world.md)) |
| Host service / state machine | `avis::driver_host` | `AVIS_DRIVER_HOST` | `apps/driver_host/host_service.*` ([05a](05a-driver-host.md)) |

## 1. Library component: `avis::network`

A thin library layer over zenoh-cpp, so applications never touch Zenoh types directly:

```cpp
namespace avis::network
{
    struct session_configuration { /* mode, connect, listen, scouting, shared_memory — mirrors app configuration */ };

    enum class reliability : std::uint8_t { best_effort, reliable };
    enum class congestion_control : std::uint8_t { drop, block };
    struct publisher_options
    {
        reliability reliability = reliability::reliable;
        congestion_control congestion = congestion_control::block;
        bool shared_memory = false;   // allocate payloads in Zenoh shared memory when the session has it enabled (§2.1)
    };

    struct scouted_node { std::string zenoh_id; node_kind kind; std::vector<std::string> locators; };   // from a Zenoh scouting reply

    // multicast scouting; completes on the IO context after `timeout` (default: the configuration's, 1 s) with every
    // node heard, de-duplicated by Zenoh id
    scout_sender scout(const session_configuration& configuration,
                       std::optional<std::chrono::milliseconds> timeout = std::nullopt);   // sender_of<…, std::vector<scouted_node>>

    class session
    {
    public:
        static result<session> open(const session_configuration& configuration);

        // confirms a link to one of a scouted node's locators (see below); connect_failed when none appears in time
        result<void> connect(std::span<const std::string> locators, std::chrono::milliseconds timeout = 5s);

        result<publisher>  declare_publisher(std::string_view key, publisher_options options = {});
        result<subscriber> declare_subscriber(std::string_view key, message_handler handler);
        result<queryable>  declare_queryable(std::string_view key, query_handler handler);   // the incoming_query can be held
        result<liveliness_token> declare_liveliness(std::string_view key);
        result<liveliness_watch> watch_liveliness(std::string_view key_pattern, liveliness_handler handler);

        // a writable payload buffer: shared memory when the publisher has it and the session supports it, heap otherwise
        result<message_buffer> allocate(const publisher& publisher, std::size_t size);

        // request/response with timeout; completes on the IO context with the first reply
        query_sender query(std::string_view key, message_buffer payload,
                           std::chrono::milliseconds timeout) const;   // sender_of<…, message_buffer>

        // the same to every matching queryable, completing with every reply
        query_all_sender query_all(std::string_view key, message_buffer payload,
                                   std::chrono::milliseconds timeout) const;   // sender_of<…, std::vector<query_reply>>

        std::string zenoh_id() const;
        bool is_local_peer(std::string_view zenoh_id) const;   // a peer on this machine, for 02a §5.4's raw-or-QOI choice
        void close();
    };
}
```

`scout` and `query` return named stdexec senders (`scout_sender`, `query_sender`), so the Workbench and the World compose discovery and request → timeout → continuation in the same style as the IO layer. Like the IO layer's senders, they complete with the value on `set_value`, a failure on `set_error(avis::error)` (`query_timeout`, `query_failed` for an error reply, `no_reply` when the queryable finishes without answering) and a stop request with `set_stopped`. Both post their completion to the runtime's IO context, or to one given to an overload. Zenoh's handlers run on Zenoh's threads and only copy and post.

- **Held queries.** A queryable's `incoming_query` can be moved out of its handler and answered later from another thread, or dropped without a reply (`no_reply` for the querier). The World and the hosts hold a retry of the step in progress this way, and defer requests that arrive while a step runs (§7.1, [02a §3.5](02a-world-host-protocol.md#35-retries-and-caches)). The query sender turns Zenoh's reply consolidation off, since the default holds every reply back until the queryable finishes the query.
- **First reply only.** `query` completes with the first reply. A query on a pattern that several queryables answer (`describe` on `avis/world/*/rpc/describe`) needs every reply with its replier's Zenoh id: `query_all` completes with a `query_reply {key, zenoh_id, payload}` per reply once every queryable has finished, or with those that came within its timeout. Error replies are left out.
- **Declarations take time to arrive.** A query sent before the queryable's declaration has reached the querier gets `no_reply`, and a sample published before a subscriber's declaration has reached the publisher is lost. So the Workbench repeats its `describe`s while a linked node hasn't answered, and every other request that gets `no_reply`, for a short while (its session's queryables are declared by `connect`), and a host that has declared its sample subscribers sends one more query to the World (`world_info`, which isn't one of its model's requests) before it answers `load`, which travels behind the declarations on the same link.
- **Zenoh version.** zenoh-c and zenoh-cpp 1.10.2, vendored prebuilt for Windows with the `shared-memory` and `unstable` features ([13 §4](13-build-and-quality.md#4-dependency-management)). The unstable API is used for query cancellation and shared memory.

## 2. Zenoh topology, discovery and binding

- **Endpoints:** without `listen` endpoints a peer listens where Zenoh's default says, a free TCP port on every interface, which scouting replies name. Windows asks once per executable to let it through the firewall; a World or host that isn't let through isn't found.
- **Mode:** peer by default. Client mode with an explicit router or endpoint is supported for networks that block multicast. Everything is configured per application ([01 §7](01-system-architecture.md#7-configuration)).
- **Three roles.** The **Workbench** owns the session and the clock. The **World** owns the simulation. **Hosts** run driving models; the Driver Host ([05a](05a-driver-host.md)) is Avis's host implementation, and the protocol only speaks of *hosts* (`host_id`, `avis/host/*`).
- **Discovery uses Zenoh scouting**, and the Workbench is the side that initiates it:
  - Worlds and hosts enable multicast scouting replies (`scouting.multicast.enabled: true`) but don't auto-connect to peers they hear (`autoconnect: []`). They answer scouting requests and wait.
  - The **Workbench** runs `network::scout` (default timeout 1 s) when the user opens *Connect* or presses *Refresh*. It connects to the locators of each replying peer, then sends `describe` to `avis/world/*/rpc/describe` and `avis/host/*/rpc/describe` to find out which peers are Avis Worlds and hosts, and what they offer (§5.2, §5.3).
  - **How the link is made.** Zenoh 1.x can't add endpoints to an open session (zenoh-c has no runtime connect, and the admin space refuses configuration changes outside `plugins/`). So the Workbench keeps Zenoh's default multicast `autoconnect`, which links it to every World and host it hears, and `session::connect(locators)` only *confirms* a link to one of a node's locators (`connect_failed` when none appears in time). Binding stays at the Avis level (`connect`, §5.4). `scouting.multicast.autoconnect` applies to gossip too, so two Worlds with `autoconnect: []` don't link through the Workbench. In client mode, or without multicast, the links come from the configured `connect` endpoints.
  - Zenoh's scouting reply carries only the node id, kind and locators, so `describe` supplies the Avis-level information.
  - **Duplicate ids** (A-97): when two `describe` replies report the same `world_id` or `host_id` from different Zenoh ids, the Workbench binds neither; the Connect dialog shows them as a conflict until one is restarted with another `--world-id` / `--host-id`. Both would answer the same `connect` key, so binding one can't be guaranteed.
  - In client mode, scouting goes through the router.
- **Session binding: the Workbench binds everything** (D-208). The Workbench generates a **session id** when it starts (16 random hex characters). The user picks one World and the hosts the scenario needs in one dialog; the Workbench sends `connect` (§5.4) to the World and to each host, all with its session id. A bound World or host answers other Workbenches with `busy`. Session-scoped keys (§3) carry the session id. Neither the World nor a host ever initiates a binding.
- **After binding** the Workbench talks to hosts only to configure them (`load`, `unload`, `layers`); the World drives their steps ([02a §3](02a-world-host-protocol.md#3-lockstep-advance-and-observe)). The Workbench never sends a step to a host.
- **Local processes.** For the single-machine case the Workbench can start a local World and Driver Host itself and bind them like scouted ones ([12 §13](12-workbench.md#13-local-processes)).
- **Transport payload:** Zenoh carries opaque bytes. Avis frames them itself (§4).

### 2.1 Shared memory

Sensor samples ([02a §5](02a-world-host-protocol.md#5-sensor-samples)) and tile payloads are large. When the World and a host share a machine, publishers marked `shared_memory` allocate their payloads in Zenoh shared memory, so local subscribers map them without a copy, and remote subscribers get them over the network as usual. It's a **buffer option on publishers**, switched by `zenoh.shared_memory.enabled` per application ([01 §7](01-system-architecture.md#7-configuration)); messages, keys and code paths are the same with the switch on or off, and the LAN path must always work without it (D-235). A spike at the start of the World's implementation checks whether the prebuilt Windows zenoh-c release includes the feature and measures a 6 MB buffer between two processes; if it doesn't hold up, the switch stays off.

**Spike outcome (task 13.6).** Supported. The prebuilt zenoh-c 1.10.2 for Windows has the feature, and Zenoh's POSIX provider works on Windows. Each session with `shared_memory.enabled` reserves one pool of `shared_memory.provider_size` bytes (default 256 MiB) when it opens. `allocate` takes a `shared_memory` publisher's buffer from it, and a full pool falls back to the heap without an error. A local subscriber gets a shared-memory sample only when its own session also has shared memory enabled; otherwise Zenoh sends it a copy. Here is a 6 MB sample sent from one process to another on the same machine, in a Release build, 100 samples 50 ms apart, over loopback TCP:

| | Shared memory | Heap path (shared memory off at both ends) |
|---|---|---|
| Latency, put to handler: median / p95 / max | ≈ 0.1 ms / 0.17 ms / 0.4 ms | ≈ 4 ms / 27–35 ms / 36–65 ms |
| Time in `put` | ≈ 20 µs | 5–8 ms |
| Copies after the publisher writes the payload | none: the subscriber reads the mapped buffer in place | the payload goes through the socket, and the subscriber reassembles it |
| Receiver CPU for 100 samples | ≤ 16 ms (the timer's resolution) | 330–590 ms |

The switch stayed `false` in `world.yaml` and `driver_host.yaml` until the World and the Driver Host ran end to end (task 21.5 switched it on). The measurement is the hidden test `[.shared_memory_benchmark]` in `tests/network/test_network_shared_memory.cpp`.

> **As implemented** (task 21.5): shared memory is **on** in the deployed `world.yaml` and `driver_host.yaml`; a missing key still means off. `system_determinism_synthetic` has a run with it on in the World, the host and the stepper, and every process's hashes are identical to the run without it (D-235). Each session with shared memory logs, when it closes, the buffers it took from its pool, those that went on the heap because the pool was full, and the samples it received in shared memory. In that run the World's 362 samples all went through its pool, the host received them all in shared memory and the stepper its 61 lidar samples. At milestone 1 it doesn't change the step rate: the KITTI-360 run gives about 120 steps/s either way (task 21.5's baseline), since a 1.5 MB lidar sample every fifth step costs little next to the step's stalls. Zenoh's transport-level optimisation for heap payloads keeps Zenoh's default.

> **As implemented** (task 21.5, after the baseline): every session turns Zenoh's message batching off (`transport/link/tx/queue/batching/enabled: false`; `zenoh.extra_json5` can turn it back on). With batching on, a message that doesn't fill a batch waits up to Zenoh's 1 ms time limit for more. On Windows that wait rounds up to the 15.6 ms timer tick, and with the lockstep's single small message in flight it stalled about one step in six. Turning it off took the KITTI-360 run from about 120 to about 190 steps/s.

> **As implemented** (task 21.3): a subscriber asks whether a sample arrived in shared memory (for the process-wide counters) only when its session has shared memory enabled. zenoh-c logs an error for every payload it's asked about that isn't in shared memory, and a session without it never receives one.

## 3. Key expressions

V = Workbench, W = World, H = host.

| Key expression | Pattern | Direction | Purpose |
|---|---|---|---|
| `avis/world/{world_id}` | liveliness | W | World presence, bound or not |
| `avis/host/{host_id}` | liveliness | H | Host presence for discovery, under the process's own id, bound or not |
| `avis/world/{world_id}/rpc/describe`, `…/rpc/connect` | queryable on W | V → W | Identity and catalogue; bind (§5.2, §5.4) |
| `avis/host/{host_id}/rpc/describe`, `…/rpc/connect` | queryable on H | V → H | Identity and model catalogue; bind (§5.3, §5.4) |
| `avis/{session}/workbench` | liveliness | V | Workbench presence; bound Worlds and hosts unbind when it disappears |
| `avis/{session}/host/{host_id}` | liveliness | H | A bound host's presence in the session, under its scenario id (§5.4); declared on `connect`, watched by the World and the Workbench for `host_lost` (§8) |
| `avis/{session}/world/{world_id}/rpc/{disconnect,load,step,unload}` | queryable on W | V → W | Workbench → World control (§5.5 to §5.7) |
| `avis/{session}/host/{host_id}/rpc/{disconnect,load,unload,layers}` | queryable on H | V → H | Workbench → host configuration (§5.8, §5.9) |
| `avis/{session}/world/{world_id}/scene/{entity,transform,vehicle,properties,geometry,tiles,event}` | pub/sub, reliable | W → V | The World's scene stream (§6) |
| `avis/{session}/host/{host_id}/scene/{entity,transform,properties,geometry,event}` | pub/sub, reliable | H → V | A host's belief and debug stream (§6) |
| `avis/{session}/world/{world_id}/status` | pub/sub, best effort | W → V | `world_status` heartbeat (§5.11) |
| `avis/{session}/host/{host_id}/status` | pub/sub, best effort | H → W, V | `host_status` heartbeat ([02a §3.4](02a-world-host-protocol.md#34-host_status)) |
| `avis/{session}/world/{world_id}/{log,telemetry}`, `avis/{session}/host/{host_id}/{log,telemetry}` | pub/sub, best effort | W, H → V | Log records and non-lockstep diagnostics (§5.12) |
| `avis/world/{world_id}/asset/{tile_id}/{lod}/{hash}` | queryable on W, bulk reply | V → W | A world tile's glTF for the Workbench's tile cache (§5.10) |
| `avis/world/{world_id}/asset/texture/{hash}` | queryable on W, bulk reply | V → W | One KTX2 texture for the Workbench's tile cache (§5.10) |
| World ↔ host keys (`…/host/{host_id}/rpc/{advance,observe}`, `…/world/{world_id}/rpc/{register_vehicle,subscribe,ground,…}`, `…/world/{world_id}/sensor/…`, `…/world/{world_id}/objects/…`, `avis/world/{world_id}/tile/…`) | | W ↔ H, observed by V | [02a §2](02a-world-host-protocol.md#2-key-expressions) |

- In session-scoped keys, `{host_id}` is the host's id in the session, the scenario's (§5.4), which may differ from the process's own `host_id` in `avis/host/{host_id}`.
- **Requests** use Zenoh queries (`get` → queryable reply), which gives timeouts and correlation without a custom RPC layer.
- **Scene updates and lockstep sensor samples** use pub/sub. They're part of a step's result, so their publishers are declared **reliable with blocking congestion control**: a publisher waits rather than drops when the network is slow, and the Workbench's silent slowdown absorbs the delay ([03 §4](03-simulation-core.md#4-tick-loop)). Zenoh fragments large payloads.
- **Logs, telemetry and status heartbeats** are best effort with drop congestion control. They never affect determinism. A lost heartbeat doesn't matter, because the next one follows 500 ms later.

## 4. Message framing

Every payload starts with a fixed 24-byte header. Integers are little-endian.

| Offset | Size | Field | Notes |
|---|---|---|---|
| 0 | 4 | `magic` | `'A','V','I','S'` |
| 4 | 2 | `protocol_major` | Incompatible changes |
| 6 | 2 | `protocol_minor` | Backward-compatible additions |
| 8 | 2 | `message_type` | `enum class message_type : uint16_t` |
| 10 | 2 | `flags` | bit 0: payload compressed (reserved), bits 1–15 reserved |
| 12 | 4 | `payload_size` | Bytes after the header |
| 16 | 8 | `sequence` | Requests and replies: the step index (or 0). Scene stream: the source's **stream sequence** (§7.3). Sensor samples: the sensor key's sequence ([02a §5](02a-world-host-protocol.md#5-sensor-samples)). Logs and telemetry: monotonic per publisher. |

Payload encoding uses the `serializer` concept (`include/avis/network/serializer.h`):

- Fixed-width scalars are little-endian. `bool` is a `u8`.
- Strings: `u32` length followed by UTF-8 bytes.
- Arrays: `u32` count followed by elements. Bulk arrays of scalars (positions, indices, colours, pixels) are written as one contiguous block, so the reader can copy them in one go.
- `optional<T>`: a `u8` presence byte, then the value. A presence byte or a `bool` other than 0 or 1 is refused.
- Eigen vectors and quaternions: raw components (`f32` or `f64`, as declared); quaternions in `w, x, y, z` order.
- A variant (a ground request's points or corridor, a geometry region): a `u8` index, then the alternative. Where another field already names the alternative (a subscription's `kind_parameters`, by its `kind`), only the alternative is written ([02a §4.5](02a-world-host-protocol.md#45-subscriptions)).
- Each struct gets one `serialize(view)` function used for both reading and writing, so the two can't drift apart: a member `serialize(View&)` or a free one found by ADL, which calls `view.field(x)` per field.
- **Enums** go through their underlying type, and each declares its valid values (`enum_values`: a contiguous range or a bit mask). A reader **refuses an unknown value** (`invalid_value`) rather than mapping it to "unknown", which is safer for lockstep: a new status value is a minor addition that the sender may use only with a peer whose minor version knows it.
- **Forward compatibility:** new fields are only appended at the end of a message. Readers ignore trailing bytes they don't understand (minor version bump).
- **No IDL.** Every contract is between Avis's own applications, so the custom serializer serves all of them, the World–host contract included (D-218). An IDL (FlatBuffers is the natural candidate) is considered only if own-process models in other languages become a goal, and then only for the World–host contract.

**Message classes and size limits.** Each message type belongs to one class:

| Class | Limit | Used by |
|---|---|---|
| Request / reply | 1 MiB | Control queries, world services, `ideal_objects` |
| Bulk request | 32 MiB | Host `load` (§5.8) and `register_vehicle` ([02a §3.1](02a-world-host-protocol.md#31-load-sequence)), which carry the vehicle's meshes; their replies are request/reply class |
| Bulk reply | 32 MiB | `tile` and `asset` fetches ([02a §7](02a-world-host-protocol.md#7-world-information-and-tiles), §5.10), timed `route` replies ([02a §6.2](02a-world-host-protocol.md#62-world-services)), `capture` results ([02a §9](02a-world-host-protocol.md#9-capture)) |
| Stream | 32 MiB | Scene stream messages; large geometry is split into chunks (§6.5) |
| Sample | 32 MiB | Sensor samples ([02a §5](02a-world-host-protocol.md#5-sensor-samples)); always pub/sub, never a query reply |

A single message over its class's limit is a `data_error`. The encoder and the decoder both check the limit (`payload_too_large`). A type has one class, so `route` replies are bulk-reply class whether timed or not. The diagnostics (`world_status`, `log_record`, `telemetry`) and `host_status` are request/reply class.

**Versions.** Three contracts carry their own `protocol_major/minor`: Workbench ↔ World, Workbench ↔ host (both under the header's version), and World ↔ host, which has its own major and minor, checked at `register_vehicle` ([02a §8](02a-world-host-protocol.md#8-versioning)). A major mismatch is refused; minor differences are handled by the append-only rule. The constants are `workbench_world_protocol`, `workbench_host_protocol` and `world_host_api` in `framing.h`, each {1, 0}. The header carries the version of the catalogue the message type belongs to, which its range tells (below). So a host's scene stream and diagnostics carry the Workbench ↔ World version, like the World's; if the two versions ever diverge, the scene stream gets a version of its own.

**Message types** (`protocol/message_type.h`) are numbered by catalogue; values are fixed once released, and a `constexpr` table gives each type's name, class and catalogue:

| Range | Catalogue | Version in the header |
|---|---|---|
| `0x01xx` | Workbench ↔ World (§5.2, §5.4–§5.7, §5.10) | `workbench_world_protocol` |
| `0x02xx` | Workbench ↔ host (§5.3, §5.4, §5.8, §5.9) | `workbench_host_protocol` |
| `0x03xx` | Scene stream (§6) | `workbench_world_protocol` |
| `0x04xx` | Diagnostics (§5.11, §5.12) | `workbench_world_protocol` |
| `0x05xx` | World ↔ host lockstep, `host_status` and registration ([02a §3](02a-world-host-protocol.md#3-lockstep-advance-and-observe)) | `world_host_api` |
| `0x06xx` | Sensor samples ([02a §5](02a-world-host-protocol.md#5-sensor-samples)) | `world_host_api` |
| `0x07xx` | World services and privileged requests ([02a §6](02a-world-host-protocol.md#6-world-services-and-privileged-requests), [§7](02a-world-host-protocol.md#7-world-information-and-tiles)) | `world_host_api` |
| `0x08xx` | `capture` ([02a §9](02a-world-host-protocol.md#9-capture)) | `world_host_api` |

`connect` and `disconnect` have a type in both the `0x01xx` and `0x02xx` ranges, since the header's version comes from the range. The `asset` and `tile` requests are the key itself and have no message type. Flag bit 0 (compressed) is reserved: decoding it is refused, and so are the other bits unless 0.

## 5. Message catalogue

### 5.1 Overview

| Group | Message | Transport | Purpose |
|---|---|---|---|
| Discovery and session | `world_describe`, `host_describe` | query | Identity and catalogues (§5.2, §5.3) |
| | `connect`, `disconnect` | query | Bind and unbind a World or host to a Workbench session (§5.4) |
| World control | `load` (World) | query | Configure the World for a run (§5.5) |
| | `step` | query | Advance time by one step; returns the status and every source's ranges (§5.6) |
| | `unload` | query | Release the run (§5.7) |
| Host configuration | `load` (host), `unload` | query | Configure a host for a run (§5.8) |
| | `layers` | query | Which debug layers the host publishes (§5.9) |
| World assets | `asset` | query (bulk) | A world tile for the Workbench's cache (§5.10) |
| Scene stream | `entity_update`, `transform_update`, `vehicle_state`, `entity_properties`, `geometry_update`, `world_tiles`, `timeline_event` | pub/sub | World state from the World; belief and debug from each host (§6) |
| Diagnostics | `world_status` | pub/sub | World heartbeat while loading or stepping (§5.11) |
| | `log_record`, `telemetry` | pub/sub | §5.12 |

Sensor samples and the published `ideal_objects` answers are observed by the Workbench on the World–host keys ([02a](02a-world-host-protocol.md)); the Workbench subscribes to them without being part of their protocol.

### 5.2 `world_describe`
- **Request**: `protocol_major/minor`.
- **Reply**: nothing in it depends on a run; the run frame comes with `load` (§5.5).

| Field | Type | Notes |
|---|---|---|
| `world_id` | string | |
| `world_version`, `host_name` | string | Shown in the connection dialog |
| `protocol_major/minor` | u16, u16 | Workbench ↔ World |
| `world_host_api_major/minor` | u16, u16 | World ↔ host ([02a §8](02a-world-host-protocol.md#8-versioning)) |
| `binding` | enum + string | `unbound`, or `bound` with the owning session id |
| `worlds[]` | `world_entry` | The worlds it can serve: `world_id`, `name`, `manifest_hash`, `extent` (bounding cells and a WGS84 box), `capabilities[]` (`recorded_actors`, `stationary_actors`, `semantics`, `textures`, `reflectivity`), `routes[]`, `spawns[]`, `recorded_time {start_ns, end_ns}`, `main_drive`. The successor of the iteration-1 data catalogue. |
| `datum` | struct | Reference ellipsoid, ITRF realisation and reference epoch ([04a §2](04a-mesh-world.md#2-reference-frames)) |
| `sensor_models[]` | `sensor_model_info` | [02a §4.2](02a-world-host-protocol.md#42-sensor-models) |
| `world_services[]`, `privileged_requests[]` | string[] | [02a §6](02a-world-host-protocol.md#6-world-services-and-privileged-requests) |
| `gpu` | struct | Adapter name, and whether the required features including DXR 1.1 are present ([01 §6.3](01-system-architecture.md#63-severity-mapping)). A World without them refuses every `load` with `gpu_unsupported` ([05 §4](05-world.md#4-loading-a-run)). |
| `debug_mode` | `{enabled u8, lease_ms u32}` | [05 §10](05-world.md#10-debug-mode) |

The Workbench reads no sensor recordings and no world asset packs. Scenario editing picks worlds, routes and spawns from this catalogue ([04 §2](04-scenario-and-dataset.md#2-run-files)).

### 5.3 `host_describe`
- **Request**: `protocol_major/minor`.
- **Reply**:

| Field | Type | Notes |
|---|---|---|
| `host_id` | string | |
| `host_version`, `host_name`, `build_id` | string | `build_id` identifies the binary (its PE time stamp and image size in hexadecimal, as symbol servers name binaries), shown in the host panel |
| `protocol_major/minor` | u16, u16 | Workbench ↔ host |
| `world_host_api_major/minor` | u16, u16 | The Workbench binds a host only to a World with the same major |
| `binding` | enum + string | `unbound` or `bound` with the session id |
| `models[]` | `{name, version, description, parameters_schema (YAML text)}` | The built-in model registry ([05a §3](05a-driver-host.md#3-model-registry)). The scenario editor uses it. |
| `debug_mode` | `{enabled u8, lease_ms u32}` | [05a §9](05a-driver-host.md#9-debug-mode) |

### 5.4 `connect` / `disconnect`
- **`connect` request**: `protocol_major/minor`, `workbench_version`, `session_id`; for a host also `as_host_id`, the scenario's id for it.
- **`connect` reply**: `status (ok | busy | version_mismatch)`, the World's or host's id. On `ok` it declares the session-scoped queryables and publishers (a host also its session liveliness token, `avis/{session}/host/{host_id}` under its scenario id) and watches `avis/{session}/workbench`.
- **A host's identity in a session** is the scenario's id (`as_host_id`, A-96). The host declares its session-scoped keys under it, and the World, the scene stream, seeds, plots, layers and markers all use it. The process's own `host_id` (`driver_host.yaml`, `--host-id`) names it only for discovery: its liveliness token and its `describe` and `connect` keys. So any Driver Host can take any scenario slot, and a run's results don't depend on which machine ran it. The slot is fixed while the host is bound: a `connect` with another `as_host_id` is `busy`, also from the same session, with the id the host has. To change it, the Workbench disconnects and reconnects the host ([12 §6.2](12-workbench.md#62-connecting-a-world-and-hosts)).
- **`disconnect` request**: empty. **Reply**: `status (ok | failed)` with a `message` (the `reply_status` that `disconnect`, `unload` and `layers` share). Any run is unloaded and the process returns to `unbound`. A request in the wrong state isn't an error for any of the three: `unload` while nothing is loaded is an `ok` no-op (§7.1).
- The Workbench refuses a peer with a different `protocol_major`, and a host whose `world_host_api_major` differs from the World's.

### 5.5 `load` (World)

The Workbench loads the World first, then each host with what the World's reply provides (§7.2).

- **Request**:

| Field | Type | Notes |
|---|---|---|
| `scenario_name` | string | |
| `world_setup` | YAML text | The world setup's content ([04 §2.3](04-scenario-and-dataset.md#23-world-setup)) |
| `timestep_ns`, `random_seed` | i64, u64 | From the scenario |
| `duration_ns` | optional i64 | Absent = `recorded`: the recorded time window ([05 §6.4](05-world.md#64-run-length)) |
| `sun_override` | optional struct | The scenario's `visualization.environment.sun` when it overrides the world's main-drive sun ([04a §8](04a-mesh-world.md#8-appearance)) |
| `hosts[]` | `{host_id, host_index u8, spawn, route optional, visibility_group, debug_mode u8}` | In scenario order; `host_index` is the position. `debug_mode` comes from the host's `describe`. |

- Loading can take long (pack index, the tiles under the spawns; the first active sets load once every host has subscribed, and step 0 waits for them, [05 §4](05-world.md#4-loading-a-run)). The World sends `world_status` with `phase = loading` meanwhile, and the Workbench's Zenoh query uses a long backstop timeout (10 min).
- **Reply**:

| Field | Type | Notes |
|---|---|---|
| `status` | enum | `ok`, `world_not_found`, `invalid_setup`, `spawn_not_found`, `route_not_found`, `gpu_unsupported`, `load_failed` |
| `message`, `diagnostics[]` | string, `{severity, path, message}` | Paths such as `world.spawns[0].at` |
| `effective_world_setup` | YAML text | With defaults filled in |
| `run_frame` | `run_frame` | Anchor cell id, WGS84 origin, datum and epoch ([04a §2.3](04a-mesh-world.md#23-run-frame)) |
| `step_count` | u64 | From `duration_ns` or the recorded window: `ceil(duration / Δt) + 1`; steps run from 0 to `step_count − 1` |
| `hosts[]` | `{host_id, vehicle_entity entity_id, initial_state vehicle_state}` | The spawn as the host's initial state, and the entity id the World gives its vehicle |

After `ok` the World is in `waiting_for_hosts` (§7.1): it waits for each listed host to register its vehicle and subscribe its sensors ([02a §3.1](02a-world-host-protocol.md#31-load-sequence)).

### 5.6 `step`
- **Request** (`step_request`): `step_index (u64)`, `simulation_time_ns (i64)` = `t_k`, the time at the *end* of the step, `delta_time_ns (i64)`.
- **Reply** (`step_result`). The step's content isn't in the reply; it travels on the scene streams and sensor keys, and the reply says which messages belong to the step.

| Field | Type | Notes |
|---|---|---|
| `step_index` | u64 | Echo |
| `status` | enum | `ok`, `host_fault`, `host_unresponsive`, `host_lost`, `data_error`, `world_fault`, `not_ready`, `out_of_order`, `end_of_data` |
| `fault` | `{host_id, message}` | When status ≠ ok; `host_id` empty for the World's own faults |
| `sources[]` | `{source, stream_first u64, stream_end u64}` | One scene stream range per source: `world`, then each host in host-index order (§7.3) |
| `sensor_ranges[]` | `{host_id, sensor_id, first u64, end u64}` | The range of every sensor key for the step ([02a §5.2](02a-world-host-protocol.md#52-sequences-and-ranges)); equal values mean no sample this step |
| `timings[]` | `{process, phases[] {name, microseconds}}` | Per process: the World's phases (actors, advance wait, compose, contacts, sensors, observe wait, publishing) and each host's (advance, samples, observe, publishing); diagnostics only, shown as signals ([12 §11.3](12-workbench.md#113-signal-plots)); excluded from determinism and `--record-hashes` ([03 §6](03-simulation-core.md#6-determinism-rules)) |

### 5.7 `unload` (World)
- **Request**: empty. **Reply**: `status (ok | failed)`, `message`. The World drops the run's state, subscriptions and registrations, releases the GPU resources of the run and stays bound. The loaded tiles stay cached for the next run of the same world.

### 5.8 `load` / `unload` (host)

- **`load` request**:

| Field | Type | Notes |
|---|---|---|
| `host_setup` | YAML text | The host setup's content ([04 §2.4](04-scenario-and-dataset.md#24-host-setup)) |
| `contact_mesh`, `display_model` | bytes, optional bytes | The glTF files the host setup names, read by the Workbench and checked against their pinned hashes; the message is bulk-request class (§4) |
| `world_id` | string | The World this host is to work with in this session |
| `host_index` | u8 | From the World's `load` (§5.5) |
| `random_seed` | u64 | `SplitMix64(scenario.random_seed, xxh3(host_id))` ([03 §6](03-simulation-core.md#6-determinism-rules)) |
| `timestep_ns`, `step_count` | i64, u64 | |
| `run_frame` | `run_frame` | From the World's reply |
| `vehicle_entity`, `initial_state` | `entity_id`, `vehicle_state` | From the World's reply |
| `route` | optional string | The route the scenario assigns; the model fetches it with the `route` service |
| `enabled_layers[]` | string[] | Debug layers to publish (§5.9) |

- The host validates its setup, creates the model from its parameters, calls `reset(initial_state)`, registers its vehicle and subscribes its sensors with the World ([02a §3.1](02a-world-host-protocol.md#31-load-sequence)), and only then replies. It sends `host_status` with `phase = loading` meanwhile.
- **`load` reply**: `status (ok | model_not_found | invalid_parameters | invalid_setup | world_refused | load_failed)`, `message`, `diagnostics[]` (paths such as `host.model.parameters.target_speed`), `effective_parameters (YAML text)`, `sensors[]` (the effective subscriptions from the World: `{name, sensor_id, key, kind, model, effective_parameters, calibration}`), `privileged[]` (which privileged requests are switched on for this host).
- A successful load starts with an **empty scene** for this host: the Workbench clears the host's entities, and the host resets its stream sequence.
- **`unload`**: empty request, `status (ok | failed)` and `message` reply. The host destroys its model instance and stays bound.

### 5.9 `layers`
- **Request**: `enabled_layers[]`. **Reply**: `status (ok | failed)`, `message`, `known_layers[]` (every layer name the model has used so far in this run).
- Allowed in every bound state. It takes effect from the next step the host starts. Disabled layers aren't drawn or published, so they cost nothing on the wire; the model's simulation results don't depend on it ([05a §6](05a-driver-host.md#6-debug-drawing-signals-and-events)).

### 5.10 `asset`
- **Keys**: `avis/world/{world_id}/asset/{tile_id}/{lod}/{hash}` for a tile's glTF and `avis/world/{world_id}/asset/texture/{hash}` for one texture; session-independent, bulk reply class. It's meant for the bound Workbench (hosts get tile payloads instead, [02a §7](02a-world-host-protocol.md#7-world-information-and-tiles)), but like `tile` it's anonymous: a Zenoh queryable doesn't know who asks, so access relies on a trusted LAN (D-302, A-89).
- **Reply**: the stored file exactly as in the world asset pack ([04a §6](04a-mesh-world.md#6-world-asset-pack)): the tile's glTF, whose `AVIS_texture_ktx2` references name its textures by hash ([08 §5](08-scene-management.md#5-assets-gltf)), or one KTX2 texture. It comes from the loaded run's pack, or any pack the World offers; its bytes are checked against the hash, and a file that isn't there, or isn't the hash's, is an error reply. Textures are shared between LODs and tiles, so each is sent once: the Workbench reads the hashes from a fetched glTF and asks only for the textures its cache lacks. It caches every file by hash ([12 §12](12-workbench.md#12-world-mesh-and-tile-cache)).

### 5.11 `world_status` (pub/sub, best effort)
A heartbeat from the World's **service thread**, every 500 ms while a `load` or `step` is in progress, and once when it ends. It proves that the World and the link are alive, and says what the World is waiting for.

| Field | Type | Notes |
|---|---|---|
| `state` | enum | The World state (§7.1) |
| `step_index` | u64 | The step in progress (0 during a load) |
| `phase` | enum | `loading`, `actors`, `advance`, `compose`, `contacts`, `sensors`, `observe`, `publishing` |
| `phase_elapsed_ms` | u32 | |
| `waiting_for[]` | `{host_id, phase (registering, advance, observe), last_heartbeat_age_ms u32, debug_mode u8}` | Hosts the World is waiting for. The Workbench shows *"Waiting for host-a: advance, 12 s"*. |
| `stream_published`, `bytes_published` | u32, u64 | This step's scene stream so far |

### 5.12 Log record and telemetry (pub/sub, best effort)
- `log_record`: `timestamp_ns (wall)`, `level`, `logger`, `message`, `step_index (u64, or max for none)`. The Workbench's log panel tags each record by source and step, so a log line can be found from the timeline ([12 §11.4](12-workbench.md#114-timeline)).
- `telemetry`: `timestamp_ns (wall)`, `counters[] {name, value f64}`: tile residency and prefetch, GPU memory, per-model memory, cumulative timings (the World's: [05 §14](05-world.md#14-logs-and-telemetry); a host's: [05a §11](05a-driver-host.md#11-hashes-logs-and-telemetry)). No scene or sensor data.

### 5.13 Not yet in the catalogue

| Message | Why it's deferred |
|---|---|
| `scene_state` query (full scene at the current step) | Needed for a Workbench that reconnects mid-run; re-synchronisation is out of scope (A-16) |
| Saved runs, a recorded World–host boundary | Recording is deferred ([00 §3](00-overview.md#3-scope-of-iteration-2)) |
| `radar` samples | No radar kind until a model needs one (D-230) |
| `best_effort` sensor delivery | Its samples would reach a model at a time that depends on the network, so runs would stop being deterministic; every subscription is lockstep for now ([02a §4.5](02a-world-host-protocol.md#45-subscriptions), A-99) |
| `map` world service | Until a map source appears ([02a §6](02a-world-host-protocol.md#6-world-services-and-privileged-requests)) |

## 6. Scene stream

Two kinds of source publish scene content, each with its **own stream sequence** (§7.3):

- **The World**: the world state. Hosted vehicles (their `vehicle_state`, once placed and validated) and their sensors (`sensor` entities from the subscriptions), recorded and stationary actors, routes, world bounds, the world's tiles (`world_tiles`), contacts (`timeline_event` and `collision.*` properties), and the World's own markers.
- **Each host**: its belief and debug output. Perceived objects, belief geometry, planned trajectories, debug layers, `control.*` and `planner.*` properties and signals on its vehicle entity, and the model's events.

Every scene stream message starts with `step_index (u64)` and carries its source's stream sequence in its header. Within a step, a source publishes in a fixed order: `entity_update`, `world_tiles`, `transform_update`, `vehicle_state`, `entity_properties`, `geometry_update`, `timeline_event`. The Workbench applies each source strictly by sequence, and the sources of a step in the order of `sources[]` (§7.3).

The Workbench doesn't interpret any of it beyond displaying it.

### 6.1 Common types

| Type | Fields |
|---|---|
| `entity_id` | `u64`, unique within a run, never reused. Bits 63–56 are the **source** (`0` World, `1` host), bits 55–48 the **host index** (`0` for the World), bits 47–0 a source-local id. `0` means "none" or "world root". A hosted vehicle's entity is the World's (source `0`); a host adds properties and children to it. |
| `pose` | `position f64x3` (run frame), `orientation f32x4` (unit quaternion w, x, y, z) |
| `color` | `u8x4` RGBA, sRGB |
| `property_value` | `u8` type tag (`boolean`, `integer`, `number`, `text`, `vector3`) followed by `u8`, `i64`, `f64`, string or `f64x3` |
| `run_frame` | `anchor_cell u64`, `origin_wgs84 f64x3` (latitude, longitude in degrees, ellipsoidal height in m), `datum`, `epoch f64` ([04a §2.3](04a-mesh-world.md#23-run-frame)) |
| `vehicle_state` | [02a §3.2](02a-world-host-protocol.md#32-advance) |

### 6.2 `entity_update`

One message per step and source that creates or deletes entities: an ordered list of operations.

| Field | Type | Notes |
|---|---|---|
| `operations[]` | `entity_operation` | Applied in order |
| ↳ `kind` | enum | `create`, `delete` |
| ↳ `entity` | `entity_id` | |
| ↳ `parent` | `entity_id` | `create` only. `0` = world root. Parents are created before children; a host may create children of its own vehicle entity. |
| ↳ `name` | string | `create` only. Shown in the scene tree. |
| ↳ `category` | enum | `create` only: `group`, `vehicle`, `actor`, `sensor`, `object`, `geometry`, `route`. Used for the tree icon and filters, never for logic. |
| ↳ `flags` | u16 | `create` only: `primary` (a hosted vehicle, a candidate for the follow camera), `pickable`, `hidden_by_default` |
| ↳ `layer` | string | `create` only: the debug layer the entity belongs to (`planner/candidates`); empty for none. The Workbench lists layers as toggles per host ([12 §11.2](12-workbench.md#112-debug-layers)). |
| ↳ `display` | `display_description` | `create` only: `shape` (`none`, `box`, `vehicle`, `mesh_asset`, `axes`, `frustum`), `extent f32x3`, `color`, `opacity f32`; for `frustum`: `horizontal_fov`, `vertical_fov`, `range`; for `mesh_asset`: the hash of a vehicle's display model or contact mesh; the Workbench already has the file, since it read it from the host setup ([04 §2.1](04-scenario-and-dataset.md#21-location-and-naming)) |
| ↳ `local_pose` | `pose` | `create` only. Relative to the parent. |

- `delete` removes the entity **and its subtree**.
- **Vehicles are root entities**, so the pose in `vehicle_state` equals the local pose. A violation is a `protocol_error` (§8). Actors sit under the World's `actors` group, which keeps an identity pose; they move with `transform_update`, which is local anyway.
- At step 0 the scene is empty; the World creates the hosted vehicles with their sensors, the actors present at `t = 0` and the routes, and each host creates its own belief entities as its model starts to publish.

### 6.3 `transform_update`
| Field | Type | Notes |
|---|---|---|
| `transforms[]` | `{entity, local_pose, extent optional<f32x3>}` | Only entities whose pose or size changed this step |
| `discontinuous[]` | `entity_id[]` | Entities in `transforms[]` whose new pose is a jump, not motion since the previous step. Each id must also appear in `transforms[]`. |

**Discontinuities.** The Workbench interpolates every entity between its previous and current pose and derives motion vectors from the pair ([03 §5](03-simulation-core.md#5-render-interpolation-and-pausing)). A jump (a reset, a recorded actor appearing, a large correction of an estimate) would smear, so a discontinuity tells the Workbench to show the new pose without interpolating, for the entity and its subtree ([08 §4.1](08-scene-management.md#41-transform-propagation)).

### 6.4 `vehicle_state`

Published by the **World** for every hosted vehicle, every step, from the state the host reported in `advance` and the World validated ([02a §3.2](02a-world-host-protocol.md#32-advance)): `entity`, then the `vehicle_state` fields (`simulation_time_ns`, `pose`, `linear_velocity`, `angular_velocity`, `acceleration`, `speed`, `steering_angle`, `discontinuity`). The Workbench applies the pose as the entity's local pose, with the discontinuity when it's set, and keeps the rest for the inspector, the follow camera and the speed and steering plots.

### 6.5 `entity_properties`
Generic key/value properties for the inspector.

| Field | Type | Notes |
|---|---|---|
| `updates[]` | `{entity, set[], removed[]}` | Only changed properties, and the numeric ones a model set this step |
| ↳ `set[]` | `{key string, value property_value, unit string}` | Dotted keys group the inspector rows: `perception.classification`, `control.steering` (rad), `planner.cost`, `collision.state` |
| ↳ `removed[]` | string | Keys to drop |

**Signals.** Every numeric property (`integer`, `number`) is a **signal**: the Workbench keeps its values over the run so far and can plot them ([12 §11.3](12-workbench.md#113-signal-plots)). A model publishes a signal by setting a numeric property on its vehicle entity or on any of its entities each step ([05a §6](05a-driver-host.md#6-debug-drawing-signals-and-events)).

### 6.6 `geometry_update`
Geometry as **chunks**, so a large surface or point map changes by delta: a host's belief geometry (drivable area, lanes, a point map, planned trajectories), its debug drawing ([05a §6](05a-driver-host.md#6-debug-drawing-signals-and-events)), and the World's routes and world bounds.

| Field | Type | Notes |
|---|---|---|
| `entity` | `entity_id` | A `geometry` or `route` entity. Vertex positions are relative to its frame. |
| `chunks[]` | `geometry_chunk` | Changed chunks only |
| ↳ `chunk` | u32 | Chunk id within the entity |
| ↳ `operation` | enum | `replace`, `remove` |
| ↳ `topology` | enum | `triangles`, `lines`, `line_strip`, `points` |
| ↳ `origin` | f64x3 | Chunk origin relative to the entity |
| ↳ `positions` | f32x3[] | Relative to `origin` |
| ↳ `indices` | optional u32[] | Triangles and lines |
| ↳ `normals` | optional f32x3[] | |
| ↳ `colors` | optional `color`[] | Per vertex |
| ↳ `style` | `geometry_style` | `color`, `opacity f32`, `lit u8`, `line_width f32` (px), `point_size f32` (m), `draw_layer` (`world`, `overlay`; not the debug layer of §6.2) |
| ↳ `labels` | optional `{position f32x3, text string}[]` | Text anchored in the chunk's frame (`debug_text`, [05a §6](05a-driver-host.md#6-debug-drawing-signals-and-events)) |
| `clear` | u8 | `1` = drop all chunks of the entity before applying `chunks` |

### 6.7 `world_tiles`
Published by the World at step 0: the tiles of the loaded world, so the Workbench can show the street the models drive through ([12 §12](12-workbench.md#12-world-mesh-and-tile-cache)).

| Field | Type | Notes |
|---|---|---|
| `anchors[]` | `{anchor_cell u64, anchor_to_run (f64x3 translation, f64x4 rotation)}` | One rigid transform per anchor cell of the world |
| `tiles[]` | `{tile_id u64, anchor_cell u64, lods[] {lod u8, hash u64}, origin f64x3, bounds (f32x3 min, max)}` | Origin and bounds in the anchor frame. One entry per stored mesh, sorted by `tile_id`: a coarser LOD is its own cell's mesh, with its own origin ([04a §3.2](04a-mesh-world.md#32-levels)), so it's an entry whose `tile_id` is that coarser cell and `lods[]` has one element. A leaf's coarser meshes are its ancestors' entries. |
| `sun` | `{direction f32x3, color f32x3}` | The run's sun: a unit direction towards the sun in the run frame, and a linear-RGB colour ([04a §8](04a-mesh-world.md#8-appearance)); an intensity, if the Workbench's lighting needs one, is appended |

The mesh itself never travels in the scene stream: the Workbench fetches missing tiles once with `asset` (§5.10).

### 6.8 `timeline_event`
Markers for the timeline ([12 §11.4](12-workbench.md#114-timeline)), and the trigger of pause on marker ([03 §5.3](03-simulation-core.md#53-pause-on-marker)).

| Field | Type | Notes |
|---|---|---|
| `events[]` | `timeline_event_entry` | |
| ↳ `kind` | enum | `contact_start`, `contact_end`, `left_drivable`, `entered_drivable`, `no_ground`, `host_fault`, `warning`, `sensor_degraded`, `sensor_no_data`, `privileged_use`, `model_event` |
| ↳ `host_id` | string | The host it concerns, or empty |
| ↳ `entity`, `other` | `entity_id` | For contacts: the vehicle and what it touched |
| ↳ `name` | string | For `model_event`: the model's event name; for contacts: the contact type (`obstacle`, `kerb`, `actor`, `vehicle`); for `privileged_use`: the request |
| ↳ `message` | string | Shown when the marker is clicked |

The World publishes contacts, drivable-area changes, `no_ground`, sensor markers, privileged use and its own warnings; hosts publish `model_event`s and their warnings. `host_fault` markers come from the Workbench itself when a `step_result` reports one. Long steps are measured and marked by the Workbench.

## 7. Lockstep protocol (Workbench ↔ World)

The Workbench pulses the World; the World pulses the hosts in two phases ([02a §3](02a-world-host-protocol.md#3-lockstep-advance-and-observe)). The Workbench is the World's only lockstep partner, and the World is the lockstep coordinator for the hosts; it never advances a host on its own.

```mermaid
sequenceDiagram
    participant V as Workbench (clock)
    participant W as World
    participant H as Driver Host(s)
    V->>W: step k (t_k, Δt)
    W->>W: advance actors to t_k
    W->>H: advance k
    H-->>W: vehicle state at t_k
    W->>W: place vehicles, contacts, compose state k
    W->>H: observe k (sensor ranges, contacts)
    H->>H: perceive, plan, decide for (t_k, t_k+1]
    H-->>W: done k (+ belief stream range)
    W-->>V: scene stream k, step_result k (all ranges)
```

### 7.1 World state machine

```mermaid
stateDiagram-v2
    [*] --> unbound
    unbound --> connected: connect
    connected --> unbound: disconnect / Workbench gone
    connected --> loading: load
    loading --> connected: load failed
    loading --> waiting_for_hosts: load ok
    waiting_for_hosts --> run: every host registered and subscribed
    state run {
        [*] --> ready
        ready --> stepping: step k (k == next_step)
        stepping --> ready: result k ok
        stepping --> faulted: host_fault / host_unresponsive / data_error / world_fault / host_lost
        stepping --> ended: end_of_data
    }
    waiting_for_hosts --> loading: load
    run --> loading: load (restart at step 0, empty scene)
    run --> connected: unload
    run --> unbound: disconnect / Workbench gone (implicit unload)
```

`describe` is answered in every state. In every bound state, `connect` from another session is answered with `busy`.

**Requests per state:**

| State | `step k` | `load` | `unload` | `disconnect` / Workbench gone |
|---|---|---|---|---|
| `unbound`, `connected` | `out_of_order` | `connected` only | `ok` (no-op) | → `unbound` |
| `loading` | `out_of_order` | deferred until the load finishes, then applied | deferred, then applied | deferred, then unload, → `unbound` |
| `waiting_for_hosts` | `not_ready` | restarts the load | → `connected` | implicit unload, → `unbound` |
| `ready` | executes if `k == next_step`; cached retry if `k == next_step − 1` (§7.2); else `out_of_order` | restarts the run | → `connected` | implicit unload, → `unbound` |
| `stepping` | if `k` is the step in progress (a Workbench retry), the query is **held** and answered with the same result; any other `k`: `out_of_order` | deferred until the step finishes | deferred | deferred, then implicit unload, → `unbound` |
| `faulted` | the failed step's cached result for its own `k`; a **retry** of a `host_unresponsive` step re-sends the pending phase to the silent host only ([02a §3.5](02a-world-host-protocol.md#35-retries-and-caches)); else `out_of_order` | restarts at step 0 (the World and, through the Workbench, every host) | → `connected` | implicit unload, → `unbound` |
| `ended` | `end_of_data` (cached) for every `k ≥ step_count` | restarts the run | → `connected` | implicit unload, → `unbound` |

- **Deferred** means the service thread queues the request and applies it as soon as the step executor returns.
- A `host_unresponsive` result leaves the World in `faulted` with the step half done: the hosts that answered keep their phase result cached, so a retry completes the step without running any host twice.
- `data_error` and `host_fault` go to `faulted`: retrying returns the same result, so only a reload or an unload leaves the state. **A lost host pauses the run**, and continuing means reloading from step 0, so a run's outcome never depends on when a process died (D-215).

### 7.2 Rules

1. **One step in flight.** The Workbench sends `step k` only after it has **committed** step `k−1`: its `step_result` arrived and every listed range is complete (§7.3).
2. **Strict ordering.** The World keeps `next_step`. `k == next_step` executes; `k == next_step − 1` returns the **cached** result and **re-publishes** the step's cached World stream messages with their original sequences, and the hosts re-publish theirs on the World's retry ([02a §3.5](02a-world-host-protocol.md#35-retries-and-caches)); any other `k` is `out_of_order`.
3. **The Workbench owns time.** Neither the World nor a host reads wall-clock time for simulation logic. All time comes from `simulation_time_ns` and `delta_time_ns`, and the Workbench alone decides when and by how much time advances.
4. **Load order.** The Workbench sends `load` to the World, then `load` to every host in parallel with the World's reply (§5.8). Step 0 is sent once every host has replied `ok`; the World answers `not_ready` before every host has registered. Step 0 covers `(−Δt, 0]`: its `advance` returns each host's initial state, so the first samples are taken at the spawn poses at `t = 0`.
5. **Inactivity timeout, not a step timeout.** A slow World or host is a **silent slowdown**, never a failure. The Workbench's timer for the in-flight `load` or `step` measures **silence**: it restarts whenever anything arrives for that request (a `world_status` heartbeat, a scene stream message or sensor sample of the step, the reply). Only when nothing has arrived for `communication_timeout` (default 5 s, `workbench.yaml` → `lockstep`) is it a communication failure (§8). The World applies the same rule to each host with `host_communication_timeout` (default 5 s, `world.yaml` → `lockstep`), over `host_status` heartbeats and phase replies, and keeps sending `world_status` while it waits, so a slow host is shown by the Workbench, never mistaken for a silent World.
   - A long step is shown, not punished. After `long_step_notice` (default 2 s) the status bar shows what the World reports, for example *"Waiting for host-a: observe, 12 s"*. The simulation stays `running`.
   - Zenoh query timeouts are only a backstop (10 min for `load`, 60 s for `step`).
6. **End of data:** the last step, `step_count − 1`, returns `end_of_data` after its content is complete, and is committed like any other step. The Workbench stops the clock.

### 7.3 Stream sequencing and commit, per source
- Each source (the World, each host) numbers its scene stream messages with its own **stream sequence**, starting at 0 after each load and increasing by one per message across that source's scene topics. The World's published `ideal_objects` answers ([02a §6.3](02a-world-host-protocol.md#63-ideal_objects)) use the World's stream sequence too.
- A host reports its range `[first, end)` for step `k` in its `observe` reply; the World's `step_result k` carries one range per source in `sources[]`, the World first and then the hosts in host-index order, and one range per lockstep sensor key in `sensor_ranges[]`.
- Zenoh doesn't order messages across topics or publishers, so the Workbench's `scene_stream` stages incoming messages per source by sequence and **commits step `k`** only when the reply has arrived and every sequence of every source range is in, plus the ranges of the sensor keys it currently **shows in 3D** (lidar points, [12 §11.1](12-workbench.md#111-sensor-views)). Camera panels don't hold the commit: they show frames as they arrive, so while playing they may be a frame behind the 3D view, and once paused they catch up (D-238). It then applies the sources in the order of `sources[]`, each in sequence order ([03 §4.3](03-simulation-core.md#43-apply_resultk)).
- Messages for future steps stay staged. Duplicates from a retry are dropped by sequence.
- Arriving messages count as activity (§7.2 rule 5). If the reply is in but sequences are missing and nothing has arrived for `communication_timeout`, it's `stream_incomplete` (§8).

### 7.4 Interaction with the clock
The clock ([03](03-simulation-core.md)) tells the coordinator when a tick is *due*. If the previous step hasn't been committed yet, the tick waits. Virtual time is clamped, so it does not run ahead. This is the **silent slowdown**: no error and no pause, just a lower effective speed. It covers every cause of slowness, World and host compute, the two hops and slow transfers alike. Only silence pauses (§7.2).

## 8. Failure handling

| Failure | Detected by | Action |
|---|---|---|
| World silent | Workbench: no heartbeat, stream message, sample or reply for `communication_timeout` | Pause. World status = `unresponsive`. **Retry** re-sends the same step (safe by rule 7.2.2). |
| Stream incomplete | Workbench: reply in, sequences missing, nothing for `communication_timeout` | Pause, `stream_incomplete`. **Retry** re-sends the step; the World and the hosts re-publish. |
| World or host slow (heartbeats keep coming) | `world_status` shows a phase running past `long_step_notice` | **No pause** (silent slowdown). The status bar shows the phase and which host it waits for. |
| Host silent | World: no `host_status`, phase reply or stream message for `host_communication_timeout` | `step_result.status = host_unresponsive` with the host id. The Workbench pauses; **Retry** re-sends the step, and the World re-sends the pending phase to the silent host only. |
| Host model fault | World, from the host's phase reply | `host_fault` with the host id and fault text, and a timeline marker. The run pauses on the fault, so the developer can inspect that step. **Reload** restarts the whole run at step 0 (the World and every host). |
| Host liveliness lost (its session token, `avis/{session}/host/{host_id}`) | World and Workbench | Pause, host shown `disconnected`, `host_lost`. Restart required (A-16). |
| World liveliness lost | Workbench; hosts | The Workbench pauses with `disconnected`. Hosts unload their run and wait. |
| Reply or message garbled | Header, magic or size validation | Pause, `protocol_error`, retry allowed |
| `data_error` (corrupt tile, oversized message) | `step_result.status` | Pause and show the error |
| Peer reappears (new liveliness) | Liveliness watch | Status `available (stale)`. The user must **reconnect and restart the scenario**: mid-run re-synchronisation is out of scope (A-16). |
| Workbench disappears | World and hosts watch the Workbench liveliness | Both unload and return to `unbound` |

**Late results after a pause on silence:** when the Workbench pauses because the World went silent, it keeps staging the reply and stream messages of the in-flight step `k`. If step `k` completes before the user acts, it's committed then, and the paused view shows it: *Retry* has nothing left to send and only resumes. A *Retry* before that sends the step again; a World still silent fails it again after `communication_timeout`. A retry sent while the World is still executing `k` is held and answered once (§7.1), so a slow step never runs twice.

A paused simulation keeps rendering; the user can move the camera and inspect entities.

> **As implemented** (task 21.4): a host killed in the middle of a step is seen two ways at once: its token goes, and the World's phase query to it ends with **no reply at all**. A live host always replies, even to refuse, so the World reports a phase query without a reply as `host_lost` too ("host-a is gone: …"), whichever it sees first; before, it was a `host_fault`. Likewise the stepper's step query to a killed World fails with no reply as the World's token goes: the stepper now lets the later fault (`world_lost`) replace the retryable failure (`request_failed`) for the same step, as the coordinator does. A World or host started again is a new run: the next load starts at step 0 (A-16). Tested by `system_world_lost` and `system_host_lost` ([13 §6](13-build-and-quality.md#6-testing-strategy)).

> **As implemented** (task 21.6): that left a narrower race, which failed `system_world_lost` in about 1 run of 3. The stepper unloads as soon as a step fails, and when the failed query came in before the token went, the coordinator was already unloading and only logged the lost World. Now a peer lost while the coordinator unloads after a failed step is reported as that step's `step_failed`, so the stepper still replaces the failure with `world_lost`. The host can also unload because the stepper asks, before it sees the World's token go; it now logs "unloading the run, as asked", and the test takes either line.

### 8.1 With a process in debug mode
When a host's `describe` reports `debug_mode.enabled` ([05a §9](05a-driver-host.md#9-debug-mode)), silence from it usually means a breakpoint, which freezes the whole process, heartbeats included. The Workbench passes the flag to the World in `load` (§5.5), and both relax their rules for that host:

| Failure | Normal host | Host in debug mode |
|---|---|---|
| Host silent | `host_unresponsive` after `host_communication_timeout` | **No timeout.** `world_status.waiting_for` shows it with `debug_mode`, and the Workbench shows *"Waiting for host-a (debug mode), 42 s"*. The step completes on its own when the host continues. *Stop* is still available. |
| Host liveliness lost | `host_lost`, pause | The World and the Workbench show *"host-a suspended?"* and keep waiting; if the token reappears, the pending phase completes normally. |

A World in debug mode ([05 §10](05-world.md#10-debug-mode)) gets the same treatment from the Workbench. Its `step` query may then reach Zenoh's 60 s backstop: the Workbench sends it again, and the World holds it (§7.1). Debug mode changes only wall-clock limits, so determinism is unaffected.

> **As implemented** (task 21.4): a long lease isn't enough on its own. Zenoh's lease tells the *others* how long to wait for the frozen host, but when the host thaws, its own Zenoh finds the World's and the Workbench's links silent for longer than *their* leases (10 s) and drops them, with their liveliness tokens. The links are made again within milliseconds, but the host used to act on the tokens at once: "the World is gone", "the Workbench is gone", unload and unbind, and the World then waited for it forever. So, symmetrically to the table above, a host in debug mode gives the World's and the Workbench's tokens `debug_peer_grace` (30 s, `host_service_options`) to come back before it unloads or unbinds. And the World, when the token of a host it marked "suspended?" appears again, re-sends the pending phase at once (the host holds it or answers from its cache, 02a §3.5), since the reply may have gone with the old links; before, it waited for the 60 s query backstop. `system_debug_mode` freezes a host (`test_sleeps` with `freeze_process`, every other thread suspended as at a breakpoint) for 12 s: with `--debug` the step completes and the run goes on; without, the World reports `host_unresponsive` after 5 s.

## 9. Security note
Zenoh sessions are unauthenticated by default. Iteration 2 runs on a trusted lab LAN (D-302). The split adds a process that **accepts poses** from others: on a shared network, anyone on the session's key space could impersonate a host. Mitigations, none enforced in this iteration: session ids of 16 hex characters (§2), Zenoh access control per key prefix and TLS through the `zenoh` configuration block, without code changes.
