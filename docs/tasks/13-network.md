# Task 13 — Network layer and protocol catalogues

| | |
|---|---|
| Milestone | **1** (the first end-to-end run). Everything here is needed before the World, the Driver Host and the Workbench's Part B can talk. |
| Design | [02 — Communication & Lockstep](../design/02-communication.md) §1–§6 (transport, discovery, keys, framing, the Workbench's catalogue, the scene stream); [02a — World–Host Protocol](../design/02a-world-host-protocol.md) §2–§9 (the World ↔ host catalogue, sensor payloads, QOI). [13 §4, §6](../design/13-build-and-quality.md#4-dependency-management) cover vendoring and the protocol tests. Decisions D-207, D-208, D-218, D-234, D-235, D-239, A-89, A-96, A-97 ([99](../design/99-decisions-and-open-questions.md)). |
| Namespace | `avis::network` (Zenoh wrapper, framing, serializer, key expressions, QOI), `avis::network::protocol` (shared types, scene stream, diagnostics), `avis::network::protocol::world` (Workbench ↔ World), `avis::network::protocol::host` (Workbench ↔ host), `avis::network::protocol::world_host` (World ↔ host, sensor payloads), `avis::network::detail` (zenoh-cpp glue) |
| New public headers | `include/avis/network/`:<br>• `error.h`, `session_configuration.h`, `session.h`, `publisher.h`, `subscriber.h`, `queryable.h`, `liveliness.h`, `scout.h`, `query.h`<br>• `message_buffer.h`, `framing.h`, `serializer.h` (moved from `apps/driver/`), `byte_views.h`, `key_expressions.h`, `qoi.h`<br>• `protocol/`: `message_type.h`, `common_types.h`, `scene_stream.h`, `diagnostics.h`<br>• `protocol/world/`: `discovery.h`, `control.h`, `asset.h`<br>• `protocol/host/`: `discovery.h`, `control.h`<br>• `protocol/world_host/`: `lockstep.h`, `registration.h`, `sensors.h`, `sensor_payloads.h`, `world_services.h`, `privileged.h`, `capture.h` |
| New sources | `lib/avis/network/`: `error.cpp`, `session.cpp`, `scout.cpp`, `query.cpp`, `framing.cpp`, `key_expressions.cpp`, `qoi.cpp`, `zenoh_configuration.cpp` (private), `zenoh_glue.h` (private); `lib/avis/network/protocol/**/*.cpp` |
| External | `external/zenoh-c-<version>/` (the prebuilt Windows release: DLL, import library, headers), `external/zenoh-cpp-<version>/` (header-only) |
| Changed | `external/CMakeLists.txt`, `external/README.md`, `include/avis/error.h` (`error_domain`: `plugin` becomes `model`, `world` is added, 01 §6.2), `lib/avis/CMakeLists.txt`, `tests/CMakeLists.txt`, `cmake/` (a post-build DLL copy for every executable) |
| Removed | `apps/driver/` (the iteration-1 Driver prototype; `serializer.h` moves, the rest is replaced by the World and the Driver Host, 05, 05a) |
| Tests | `tests/network/`: `test_network_error.cpp`, `test_network_public_headers.cpp`, `test_network_serializer.cpp`, `test_network_framing.cpp`, `test_network_key_expressions.cpp`, `test_network_session.cpp`, `test_network_query.cpp`, `test_network_scout.cpp`, `test_network_shared_memory.cpp`, `test_network_qoi.cpp`, `test_protocol_world.cpp`, `test_protocol_host.cpp`, `test_protocol_world_host.cpp`, `test_protocol_scene_stream.cpp`, `test_protocol_loopback.cpp`; helpers `tests/helpers/network_fixture.h`, `fake_world.h/.cpp`, `fake_host.h/.cpp` |
| Prerequisites | [Task 1](01-foundations.md) (`avis::error`, logging), [Task 3](03-parallel-scheduler.md), [Task 4](04-library-runtime.md) (the runtime's IO context), [Task 5](05-io-layer.md) (`avis::sender_of`, the asio sender helpers, `sync_wait_result`), [Task 8.1](08-graphics-shaders-and-pipelines.md) (xxHash, for `generate_session_id` tests and hashes in messages), [Task 10.1](10-scene-management.md) (`simulation/time.h` for `step_index`) |

The network layer is a thin wrapper over zenoh-cpp, so applications never touch Zenoh types. It covers sessions, publishers (with an optional shared-memory buffer), subscribers, queryables, liveliness and scouting, plus `query` as a named sender with a timeout. On top of it sit the Avis framing (a 24-byte header), the serializer, QOI image coding, and **three message catalogues**: Workbench ↔ World, Workbench ↔ host, and World ↔ host with its sensor payloads (02 §5, 02a). A **fake World** and a **fake host** answer the protocols over loopback sessions, so the Workbench, the World and the Driver Host are each tested against the other side without its process.

**Not in this task.**
- The Workbench's discovery, lockstep coordinator, scene stream and sensor observer (task 12 Part B).
- The World's service, host coordinator, request handlers and scene publisher (task 19), and the Driver Host's service and World client (task 20). The fakes here implement just enough of the state machines of 02 §7.1 and 02a §3.6 for tests.
- Inactivity timers and retry policy, which belong to the coordinators. This task gives them the pieces: a query timeout as a backstop, and stop-request cancellation.

```mermaid
flowchart LR
    s1[13.1 Vendor zenoh-c,<br/>zenoh-cpp] --> s2[13.2 Errors, configuration,<br/>session]
    s2 --> s3[13.3 Pub/sub, liveliness,<br/>shared memory]
    s2 --> s4[13.4 Queryables,<br/>query sender]
    s2 --> s5[13.5 Scouting]
    s3 --> s3b[13.6 Shared-memory spike]
    s6[13.7 Serializer] --> s7[13.8 Framing,<br/>message_buffer]
    s7 --> s8[13.9 Key expressions]
    s7 --> s9[13.10 Shared types,<br/>scene stream, diagnostics]
    s9 --> s10[13.11 Workbench ↔ World,<br/>Workbench ↔ host]
    s9 --> s11[13.12 World ↔ host,<br/>sensor payloads, QOI]
    s3 --> s12[13.13 Fake World, fake host,<br/>loopback tests]
    s4 --> s12
    s5 --> s12
    s8 --> s12
    s10 --> s12
    s11 --> s12
    s12 --> s13[13.14 Docs, cleanup]
```

**Order.** The serializer, framing and catalogues (13.7–13.12) need no Zenoh and can be done in parallel with the wrapper (13.1–13.5). The shared-memory spike (13.6) comes early because its outcome decides whether `zenoh.shared_memory.enabled` can ever be switched on (02 §2.1). Everything meets in the fakes (13.13).

## Conventions for this task
- **No Zenoh in public headers.** `include/avis/network/` never includes zenoh-cpp or zenoh-c headers. The wrapper classes hold their zenoh-cpp objects behind a pimpl or an opaque `std::unique_ptr<detail::…>`. The public-header check of 13.2 enforces it (13 §9).
- **Callbacks run on Zenoh threads.** Subscriber, queryable and liveliness handlers are called on Zenoh's own threads. Each wrapper documents this, and handlers only copy data and post. Senders complete on the IO context (02 §1): Zenoh callbacks post their completion with `asio::post` onto the runtime's IO context.
- **Named senders** (D-66): `scout_sender` and `query_sender`, each with `static_assert(avis::sender_of<…, …>)`. Both complete with `set_value(T)`, `set_error(avis::error)` or `set_stopped()`. 02 §1's `sender_of<result<T>>` becomes a sender of `T` with errors on the error channel, matching the IO layer (see Open points).
- **Segregated catalogues** (02a §1). Each catalogue is its own header group. A host-side component includes only `protocol/host/` and `protocol/world_host/`; nothing in `protocol/world_host/` includes `protocol/world/` or `protocol/host/`. A grep check in 13.14 enforces the direction.
- **Errors** use `error_domain::network` for transport failures (open, declare, timeout) and `error_domain::protocol` for framing and decoding failures (magic, version, size, truncated payload).
- **Tags.** `[network][unit]` covers the serializer, framing, key expressions, QOI and messages, with no session. `[network]` covers tests that open Zenoh sessions: loopback peer mode with multicast scouting **off** and explicit `tcp/127.0.0.1:<port>` endpoints, so tests don't touch the LAN. `[network][scouting]` tests use multicast on loopback and are skipped where multicast is blocked. Tests pick free ports through a helper, never fixed ones.

## 13.1 Vendor zenoh-c and zenoh-cpp
13 §4, 00 §6.

- [x] Vendor the prebuilt zenoh-c release for `x86_64-pc-windows-msvc` (DLL, import library, headers, licence) under `external/zenoh-c-<version>/`, and the matching header-only zenoh-cpp under `external/zenoh-cpp-<version>/`. The versions must match. Pick the latest 1.x release at vendoring time, and prefer a package **built with the shared-memory feature** (`shared-memory` and `unstable` features of zenoh-c), since 13.6 needs it (see Open points).
- [x] `external/CMakeLists.txt`: an `IMPORTED` shared target `zenohc::lib` (DLL plus import library) and an `INTERFACE` target `zenohcxx::zenohc` linking it, with `ZENOHCXX_ZENOHC` defined. No download, no Rust toolchain.
- [x] `AVIS_LIB` links `zenohcxx::zenohc` **PRIVATE**. Every executable (`AVIS_TESTS`, `AVIS_WORKBENCH`, and later `AVIS_WORLD`, `AVIS_DRIVER_HOST`, `AVIS_STEPPER`) gets a post-build step that copies `zenohc.dll` next to it: a function `avis_deploy_runtime_dependencies(<target>)` in `cmake/AvisRuntimeDependencies.cmake`.
- [x] `external/README.md`: an entry with the version, licence (EPL-2.0 or Apache-2.0), the features the package was built with and the upstream URLs.

**Tests:**
- [x] `test_external_dependencies.cpp`: open and close a zenoh-cpp session in peer mode with scouting off (a smoke test, through the private glue header).
- [x] A fresh configure downloads nothing new (same check as task 0).

## 13.2 Errors, configuration, session
02 §1, §2, 01 §6.2, §7.

- [x] `include/avis/error.h`: rename `error_domain::plugin` to `model` and add `world` (01 §6.2). Fix every use (`grep -rn "error_domain::plugin"`).
- [x] `network/error.h` and `.cpp`:
  - `network_error_kind`: `session_open_failed`, `declaration_failed`, `invalid_key_expression`, `invalid_configuration`, `query_timeout`, `query_failed`, `no_reply`, `publish_failed`, `shared_memory_unavailable`
  - `protocol_error_kind`: `bad_magic`, `unsupported_major_version`, `unknown_message_type`, `payload_size_mismatch`, `payload_too_large`, `truncated_payload`, `invalid_value`

  Both with `to_string`, `make_error` and `is_error`, in the style of the IO and graphics error headers.
- [x] `network/session_configuration.h`: `session_configuration` with `mode` (peer, client), `connect[]` and `listen[]` endpoints, `scouting { multicast_enabled, multicast_address, multicast_interface, autoconnect[], timeout }`, `shared_memory { enabled }`, `lease` (for debug mode, 05a §9: `debug.zenoh_lease`), and `extra_json5` (TLS, access control, 02 §9). `parse_session_configuration(const YAML::Node&)` reads the `zenoh` block of `workbench.yaml`, `world.yaml` and `driver_host.yaml` (01 §7) and returns `result<…>` with key paths. It lives in a private source; the public header takes a `std::string_view` of YAML text so yaml-cpp stays private.
- [x] `zenoh_configuration.cpp` (private) maps the configuration onto `zenoh::Config` with `insert_json5` per key, and reports invalid values as `invalid_configuration` with Zenoh's message.
- [x] `network/session.h`: `session::open(configuration) → result<session>` (move-only), `connect(locators)`, the `declare_*` calls of 13.3–13.4, `allocate` (13.3), `query` (13.4), `zenoh_id()` as a hex string, `is_local_peer(zenoh_id)` (whether a peer runs on this machine, for 02a §5.4's raw-or-QOI choice; see Open points) and `close()`. Closing undeclares everything still declared; running handlers finish first. A handler must never close its own session, and debug builds check it.
- [x] `test_network_public_headers.cpp`: a generated include list over `include/avis/network/`, like the RHI, graphics and scene checks. It fails when a Zenoh header is reached (the `ZENOH_` and `ZENOHCXX_` macros).

**Tests** (`test_network_error.cpp` `[network][unit]`, `test_network_session.cpp` `[network]`):
- [x] Every error kind has a distinct `to_string`.
- [x] `parse_session_configuration` covers both modes, defaults, the endpoint syntax, `scouting.multicast.autoconnect: []`, `shared_memory`, the lease, and key-path errors.
- [x] Two peer sessions on loopback with explicit endpoints open, see each other and close cleanly. An invalid endpoint is `session_open_failed` with Zenoh's message.

## 13.3 Publishers, subscribers, liveliness, shared-memory buffers
02 §1, §2.1, §3.

- [x] `network/publisher.h`: `publisher_options { reliability; congestion_control; bool shared_memory; }` with 02 §1's defaults (reliable, block, no shared memory); `publisher::put(message_buffer)` returns `result<void>` and blocks under back-pressure with `block`. Move-only, undeclared on destruction.
- [x] `session::allocate(const publisher&, size) → result<message_buffer>`: a buffer in Zenoh's shared-memory provider when the publisher has `shared_memory` and the session has it enabled, a heap buffer otherwise. The caller can't tell the difference: the same `put`, the same subscriber view (02 §2.1, D-235). *As implemented: the 13.6 spike added the shared-memory branch; `message_buffer` itself (13.8) was implemented here, since `put` and `allocate` need it.*
- [x] `network/subscriber.h`: `message_handler = std::move_only_function<void(message_view sample)>`, called on a Zenoh thread with the payload bytes and the key. `message_view` is valid only during the call; `message_buffer::copy_of(view)` copies it out. A shared-memory sample is read in place when it's one slice. Move-only, undeclared on destruction, after which no handler runs.
- [x] `network/liveliness.h`: `liveliness_token` (undeclared on destruction) and `liveliness_watch` with `liveliness_handler(key, liveliness_event::{appeared, disappeared})`, including tokens that already exist (Zenoh's history option), so a Workbench that starts after a World sees it.

**Tests** (`[network]`, loopback):
- [x] 1,000 reliable puts arrive in order on one topic. A 32 MiB payload arrives intact.
- [x] A best-effort publisher with `drop` never blocks (a subscriber that sleeps in its handler).
- [x] Liveliness: a token declared before the watch is `appeared`; undeclaring it, or closing its session, is `disappeared` within the lease.
- [x] A subscriber destroyed while messages are in flight gets no handler call afterwards.
- [x] With `shared_memory.enabled: false`, a `shared_memory` publisher's `allocate` returns a heap buffer and the round trip works unchanged.

## 13.4 Queryables and the query sender
02 §1, §3, §7.1.

- [x] `network/queryable.h`: `query_handler(incoming_query)`, called on a Zenoh thread. `incoming_query` has `key()`, `payload()`, `reply(message_buffer)` and `reply_error(message_buffer)`. It's **movable out of the handler**, so a service thread can hold a query and answer later: the held retry of 02 §7.1 and 02a §3.5, and the deferred requests while a step runs. A query destroyed without a reply finishes with no reply (`no_reply` for the querier). *As implemented: the query holds a shallow clone of Zenoh's query, so Zenoh finishes it when the last owner drops it. A reply goes out on the query's key, or on the queryable's when the query's key has wildcards. A reply Zenoh refuses is `publish_failed`.*
- [x] `network/query.h`: `query_sender session::query(key, message_buffer payload, std::chrono::milliseconds timeout)`. It completes with the first reply's `message_buffer`, with `query_timeout`, `query_failed` (error reply) or `no_reply`. It's stoppable: a stop request cancels the pending query and completes with `set_stopped`; a late reply is ignored. The completion is posted to the IO context. *As implemented:*
  - *The completion goes to the runtime's IO context, or to the one passed to an overload, `query(io::io_context&, key, payload, timeout)`. Failures found at start (a bad key, a closed session) complete inline.*
  - *The query registers with the IO context's operation registry, so `io_context::request_stop()` stops it.*
  - *Stops and timeouts cancel the Zenoh get through a cancellation token (zenoh-c's unstable API). Zenoh's own get timeout is set 1 s later, as a backstop.*
  - *The get asks for no reply consolidation. Zenoh's default holds every reply back until the queryable finishes the query, so a held query's reply would arrive only when it was dropped. See Open points.*
  - *An error reply's payload goes into the `query_failed` message, as text when it reads as text.*
- [x] **Bulk replies** (02 §4: `tile`, `asset`, timed `route`, `capture` payloads) use the same query path with their class's limit; the reply is one Zenoh reply that Zenoh fragments. *As implemented: the reply is copied out of Zenoh into one `message_buffer`; the class limit is checked by the framing (13.8).*

**Tests** (`test_network_query.cpp`, `[network]`):
- [x] A round trip with a 1 MiB request and reply, and a 32 MiB bulk reply.
- [x] A queryable that never replies times out within 20% of the timeout.
- [x] A held query answered from another thread 500 ms later completes the sender.
- [x] A query dropped unanswered gives `no_reply`.
- [x] A stop request completes with `set_stopped`, and a reply arriving afterwards does nothing.
- [x] 100 concurrent queries complete with their own replies.

## 13.5 Scouting
02 §2, A-97.

- [x] `network/scout.h`: `scouted_node { zenoh_id; node_kind kind; std::vector<std::string> locators; }`, `node_kind { peer, router, client }`.
- [x] `scout_sender scout(configuration, timeout)` collects every hello for `timeout` (default 1 s), de-duplicated by Zenoh id, then completes on the IO context. Stoppable. *As implemented:*
  - *The default timeout is `configuration.scouting.timeout`. An overload takes the IO context, as `query` does.*
  - *zenoh-c's `z_scout` blocks for its whole timeout, so each scout runs on a short-lived thread of its own. A stop completes at once; the thread finishes at its timeout and its hellos are ignored.*
  - *Repeated hellos merge their locators. The nodes come sorted by Zenoh id.*
  - *A configuration Zenoh rejects, or can't scout with, is `invalid_configuration`.*
  - *zenoh-cpp's `Hello::get_locators()` returns views into an array it has already freed, so the locators are read through zenoh-c.*
  - *Query and scout share one private completion core (`lib/avis/network/posted_completion.h`).*
- [x] World- and host-side settings: a session with multicast scouting enabled and `autoconnect: []` answers scouting but connects to nobody (02 §2). A test checks it.

**Tests** (`test_network_scout.cpp`, `[network][scouting]`):
- [x] A World-style session is found by `scout` with its locators, and `session::connect(locators)` connects to it.
- [x] Two World-style sessions don't connect to each other.
- [x] `scout` with nothing to find completes with an empty list after the timeout.
- [x] Skipped with a message when multicast isn't available. *As implemented: each test scouts on a multicast port of its own, so tests don't hear each other or another Zenoh on the machine. "Connects" means the Workbench-style session (Zenoh's default autoconnect, same multicast group) links to the World, and `connect` confirms the link.*

## 13.6 Shared-memory spike
02 §2.1, D-235.

The design asks for this spike "at the start of the World's implementation". It decides whether `shared_memory.enabled` can be switched on, never whether the code path exists: messages, keys and code are the same either way.

- [x] Check whether the vendored zenoh-c release has the shared-memory API (`z_shm_provider_*`). If not, record it, keep `allocate` on the heap path (13.3), and stop here. *As implemented: it has. zenoh-c 1.10.2's prebuilt Windows package exports the API, and Zenoh's POSIX provider works on Windows.*
- [x] If it has: implement `allocate`'s shared-memory branch (a POSIX-style provider of a configured size, default 256 MiB, with a fallback to the heap when it's full), and measure a 6 MB buffer published from one process and received in another on the same machine: latency, copies, CPU, against the heap path. *As implemented:*
  - *The size is `shared_memory.provider_size` (YAML `provider_size: 256MiB`; sizes are `<integer>[B|KiB|MiB|GiB]`).*
  - *The pool (private, `lib/avis/network/shared_memory.h`) is reserved when the session opens, only when `enabled` is set. A pool Zenoh can't create fails the open with `shared_memory_unavailable`, and so does `enabled` on a zenoh-c built without the feature.*
  - *Allocation uses Zenoh's `alloc_gc_defrag`, which reclaims released buffers and never waits. When nothing fits, the buffer goes on the heap and the event is logged at debug level.*
  - *A shared-memory buffer becomes the Zenoh payload without a copy. A size of 0, or a publisher without `shared_memory`, stays on the heap.*
  - *A local subscriber maps the buffer only when its own session has shared memory too; otherwise Zenoh sends it a copy.*
  - *Process-wide counters (allocated, fell back, received in shared memory) serve the measurement and white-box tests.*
  - *The measurement is the hidden test `[.shared_memory_benchmark]`.*
- [x] Record the outcome in 02 §2.1, `external/README.md` and the README's open points: supported or not, the numbers, the provider size. The `shared_memory.enabled` default stays `false` in `world.yaml` and `driver_host.yaml` until the World and the Driver Host run end to end (task 21). *As implemented: supported. Release build, 6 MB between two processes, 100 samples: shared memory median ≈ 0.1 ms (p95 0.17 ms), `put` ≈ 20 µs, receiver CPU ≤ 16 ms; heap path median ≈ 4 ms (p95 27–35 ms), `put` 5–8 ms, receiver CPU 330–590 ms. The 01 §7 examples gained `provider_size`.*

**Tests** (`test_network_shared_memory.cpp`, `[network]`, skipped without the feature):
- [x] A 6 MB shared-memory payload arrives intact in a second session in the same process and in a child process (the test spawns itself with an argument). *As implemented: the child is this executable running the hidden case "shared-memory child process", with its settings in its environment, and it writes what it received to a file. Both cases check that the payload arrived in shared memory. A further case checks that a child without shared memory receives a copy.*
- [x] A full provider falls back to the heap without an error. *As implemented: also, the slot is reused once the receiver releases it, an empty buffer and a plain publisher stay on the heap, and a pool Zenoh can't create gives `shared_memory_unavailable`.*

## 13.7 Serializer
02 §4.

- [x] Move `apps/driver/serializer.h` to `include/avis/network/serializer.h`, in namespace `avis::network`, keeping its concept: one `serialize(view)` per struct, used for both reading and writing. *As implemented: a struct has a member `serialize(View&)` or a free `serialize(T&, View&)` found by ADL, and calls `view.field(x)` for each field; `serialize_fields` dispatches. The prototype's `serializer` class is gone (its dispatch suppressed ADL). Enums declare their valid values with an ADL function `enum_values(E)` returning `enum_range<E>` (contiguous) or `enum_flags<E>` (a bit mask); an enum without one doesn't compile. `apps/driver/simulator_driver.cpp` still includes the old header; it isn't built, and 13.14 deletes it.*
- [x] `network/byte_views.h`: `byte_writer` (appends to a `std::vector<std::byte>` or writes into a `message_buffer` of known size, for shared memory) and `byte_reader` (bounds-checked; a short read sets a sticky `truncated` error; `finish()` returns `result<void>`). *As implemented: `byte_writer` also counts only (default-constructed), for sizing a shared-memory buffer, and its errors are sticky too: `payload_too_large` for a full fixed buffer or a length over `u32`, `invalid_value` for an undeclared enum value or a `bulk_block` whose length field disagrees; its `finish()` gives the bytes written. Helpers `serialized_size`, `to_bytes` and `from_bytes<T>`. Both views count their copy operations (`copies()`), for the bulk test.*
- [x] Both views handle: little-endian fixed-width scalars, `bool` as `u8`, enums through their underlying type with a range check on read, `std::string` (`u32` length + UTF-8, not validated), `std::vector<T>` (`u32` count; trivially copyable `T` as one bulk block, with the count checked against the remaining bytes before allocating), `std::optional<T>` (presence `u8`), Eigen fixed-size vectors and quaternions (`w, x, y, z`), and `bulk_block<T>` for blocks whose length comes from another field (lidar channels, image rows). *As implemented: bulk elements are arithmetic types other than `bool`, Eigen fixed-size matrices of them without padding, and types that opt in with `enable_bulk_serialization<T>`; a non-bulk vector's count is checked against the remaining bytes at one byte per element. `bool` and presence bytes other than 0 or 1 are `invalid_value`. `std::vector<bool>` doesn't compile. Eigen matrices are written in storage order.*
- [x] **Forward compatibility:** the reader ignores trailing bytes after the last known field; the writer never writes them.

**Tests** (`test_network_serializer.cpp`, `[network][unit]`):
- [x] Round trips for every supported type, empty strings and vectors, absent optionals, quaternions in `w, x, y, z` order.
- [x] Little-endian layout byte by byte for `u16`, `i64`, `f64`.
- [x] A bulk `std::vector<Eigen::Vector3f>` of 100,000 elements is one `memcpy`. *As implemented: checked through `copies()`: the count and one block, on both sides.*
- [x] Every truncation point of a sample struct gives `truncated_payload`, never a crash (all prefixes, under ASan). A count of 2³² − 1 fails without allocating. *As implemented: run in Debug only; there is no ASan preset yet, so the ASan run waits for 13.14's.*
- [x] A reader for version *n* reads a struct written by version *n + 1* with an extra trailing field.

## 13.8 Framing and `message_buffer`
02 §4.

- [x] `network/framing.h`: `frame_header { magic; protocol_major; protocol_minor; message_type; flags; payload_size; sequence; }`, exactly 24 bytes little-endian; `encode_message<T>(sequence, const T&) → message_buffer`; `encode_message_into(message_buffer&, …)` for a pre-allocated (shared-memory) buffer; `decode_header(span) → result<frame_header>` (magic, major, known type, `payload_size == remaining`, the class limit); `decode_message<T>(span) → result<std::pair<frame_header, T>>`. *As implemented: the encoders return `result<…>`, since a message can be over its class's limit. `encoded_size(message)` gives the frame size for `session::allocate`, and `encode_message_into` needs a buffer of exactly that size (`payload_size_mismatch` otherwise). A message is a `framed_message`: serializable both ways, with a `static constexpr protocol::message_type type` that is in the table. `decode_header` checks the magic, then the type, the major of the type's catalogue, the flags, the size and the limit; a frame shorter than 24 bytes is `truncated_payload`. `decode_message` of another type is `unknown_message_type`. `encode_header` and `make_header` are public too, for tests and tools.*
- [x] **Three version pairs** (02 §4): `workbench_world_protocol`, `workbench_host_protocol` and `world_host_api`, each `{1, 0}` to start. The header carries the version of the catalogue the message belongs to; `message_type`'s range tells which. *As implemented: 0x01xx, 0x03xx and 0x04xx carry `workbench_world_protocol`, 0x02xx `workbench_host_protocol`, 0x05xx–0x08xx `world_host_api`. A host's scene stream and diagnostics therefore carry the Workbench ↔ World version (see Open points).*
- [x] **Message classes** (02 §4): request/reply (1 MiB), bulk request (32 MiB: host `load`, `register_vehicle`), bulk reply (32 MiB: `tile`, `asset`, timed `route`, `capture` payloads), stream (32 MiB), sample (32 MiB). Each message type names its class; the encoder and the decoder check the limit (`payload_too_large`), so the World can turn an oversized message into `data_error`. *As implemented: `route_reply` is bulk-reply class whether timed or not, since a type has one class. The diagnostics (`world_status`, `log_record`, `telemetry`) and `host_status` are request/reply class (1 MiB), which 02 §4's table doesn't list.*
- [x] Flags: bit 0 (compressed) is reserved and decoding it is `invalid_value`; other bits must be 0.
- [x] `network/message_buffer.h` (done in 13.3): owned bytes (heap or shared memory) with `span()`, `copy_of(view)`, move-only (`clone()` is explicit).
- [x] `protocol/message_type.h`: `enum class message_type : std::uint16_t`, ranges per catalogue: 0x01xx Workbench ↔ World, 0x02xx Workbench ↔ host, 0x03xx scene stream, 0x04xx diagnostics, 0x05xx World ↔ host lockstep and registration, 0x06xx sensor samples, 0x07xx world services and privileged requests, 0x08xx capture. Values are fixed once released. *As implemented: every message of 13.10–13.12 has its value now, numbered from 0x01 within its range, with a `constexpr` table of name, class and catalogue (`message_types`, `find_message_type`, `class_of`, `payload_limit`). `connect` and `disconnect` have a type in each range (`world_connect_request` 0x0103, `host_connect_request` 0x0203), since the header's version comes from the range; 13.11's shared structs take the type from their catalogue. The `asset` and `tile` requests are keys, with no message type.*

**Tests** (`test_network_framing.cpp`, `[network][unit]`):
- [x] The header encodes to 02 §4's table byte by byte.
- [x] Decoding rejects a bad magic, another major version, an unknown type, a size mismatch either way, and an oversized payload per class. It accepts a higher minor version.
- [x] Round trip of a sample message; `sequence` survives. `decode_message` with the wrong type fails without decoding the payload. *As implemented: also reserved flags, a frame shorter than a header, both limits of every class on the encoder and the decoder, a pre-allocated buffer of the right and wrong size, a newer minor's appended field, and the type table (unique values and names, each in its catalogue's range).*

## 13.9 Key expressions
02 §3, 02a §2.

- [x] `network/key_expressions.h`, builders for every row of 02 §3 and 02a §2: *As implemented: in namespace `avis::network::keys`, since names such as `sensor`, `objects` and `world_status` would clash with the catalogues' types. Each builder with an id returns `result<std::string>`; the wildcards with no parts return `std::string`. The choices are enums (`discovery_method`, `world_method`, `host_method`, `world_scene_channel`, `host_scene_channel`, `capture_part`, `tile_filter` `ground | drivable | obstacle | all` from 02a §7.2), each with `to_string`. `sensor_id` is a `u32`, `tile_id` a `u64`, `lod` a `u8` and hashes a `u64`, so those parts are valid when built. Added for the queryables and subscribers of 13.13 and tasks 12, 19 and 20: the patterns `all_session_host_liveliness(session)`, `all_host_sensors(…)`, `all_capture_payloads(…)`, `all_world_asset_tiles`, `all_world_asset_textures` and `all_world_tiles`, and the parsers `parse_world_asset_tile`, `parse_world_asset_texture`, `parse_world_tile`, `parse_sensor` and `parse_capture_payload`.*
  - discovery: `world_liveliness(world_id)`, `host_liveliness(host_id)`, `world_rpc(world_id, describe | connect)`, `host_rpc(host_id, describe | connect)`, the wildcards `all_world_describe()`, `all_host_describe()`, `all_world_liveliness()`, `all_host_liveliness()`
  - session: `workbench_liveliness(session)`, `session_host_liveliness(session, host_id)`, `session_world_rpc(session, world_id, disconnect | load | step | unload | register_vehicle | subscribe | world_info | ground | route | world_geometry | ideal_objects | capture)`, `session_host_rpc(session, host_id, disconnect | load | unload | layers | advance | observe)`
  - streams: `world_scene(session, world_id, entity | transform | vehicle | properties | geometry | tiles | event)`, `host_scene(session, host_id, entity | transform | properties | geometry | event)`, `world_status`, `host_status`, `world_log`, `world_telemetry`, `host_log`, `host_telemetry`
  - World ↔ host data: `sensor(session, world_id, host_id, sensor_id)`, `objects(session, world_id, host_id)`, `capture_payload(session, world_id, capture_id, sample | recorded)`
  - session-independent: `world_asset_tile(world_id, tile_id, lod, hash)`, `world_asset_texture(world_id, hash)`, `world_tile(world_id, tile_id, lod, hash, filter)`
- [x] Ids are validated: `[A-Za-z0-9_-]` only, since Zenoh reserves `/`, `*`, `$`, `#` and `?`. Hashes are 16 hex characters, tile ids and LODs decimal. An invalid part is `invalid_key_expression`. *As implemented: ids must be non-empty, and the error names the part ("the host id 'a/b' …"). The session id is checked as an id, not as 16 hex characters, so tools and tests may use their own. The builders write hashes as 16 lowercase hex characters; the parsers accept only that, and only canonical decimal (no sign, no leading zero) within the field's range.*
- [x] `generate_session_id()` returns **16** random lowercase hex characters (02 §2), from `std::random_device` (not simulation logic).

**Tests** (`test_network_key_expressions.cpp`, `[network][unit]`):
- [x] Every builder gives the exact string of 02 §3 and 02a §2.
- [x] Ids with `/` or `*` are rejected. Session ids are 16 hex characters and differ across 1,000 calls. *As implemented: also empty ids and `$`, `#`, `?`, spaces, dots and non-ASCII, for every id position; the parsers read back what the builders make and reject other shapes, bad hashes, non-canonical or out-of-range numbers and unknown filters or parts.*

## 13.10 Shared types, scene stream, diagnostics
02 §5.11, §5.12, §6.

- [x] `protocol/common_types.h` (02 §6.1): `entity_id` (`u64`) with `make_entity_id(source, host_index, local)`, `source_of`, `host_index_of`, `local_of` (bits 63–56, 55–48, 47–0); `pose { Eigen::Vector3d position; Eigen::Quaternionf orientation; }`; `color`; `property_value` (5 tags); `run_frame { anchor_cell, origin_wgs84, datum, epoch }`; `vehicle_state` (02a §3.2: time, pose, linear and angular velocity, acceleration, speed, steering angle, discontinuity); `diagnostic { severity, path, message }`; `phase_timings { name, microseconds }[]`. *As implemented: `entity_id` is a `u64` alias with `no_entity`, `entity_source` (`world`, `host`), and `make_entity_id` truncates the local id to 48 bits. `pose` defaults to the identity. `color` opts into bulk serialization, so per-vertex colours are one block. `property_value` holds a `std::variant` in the tag's order and refuses an unknown tag (`invalid_value`). `datum` is `{ realisation u8, epoch f64 }` as in 04a's `avis::geo::datum` (that component doesn't exist yet). `severity` is `info | warning | error`; `phase_timing` has `microseconds` as a `u64`.*
- [x] `protocol/scene_stream.h`. Every message starts with `step_index`: *As implemented: the operation kinds are `create` and `remove` (`delete` is a keyword); a `remove` carries only its kind and entity. Every `display_description` field is on the wire whatever the shape. The `vehicle_state` message is `vehicle_state_update`, since `vehicle_state` is the shared struct; its type is still `message_type::vehicle_state`. The tile list's element is `tile_entry`, the anchors' `tile_anchor` (translation f64x3, rotation as an f64 quaternion). `sun` is `{ direction f32x3 (towards the sun, run frame), color f32x3 (linear RGB) }`: 02 §6.7 only says "direction and colour" (see Open points). `entity_flags` is a bit-set enum with `|`, `&` and `has_flag`. The order is `scene_stream_order`, with `scene_stream_rank` and `follows_scene_stream_order`; a source may repeat a type within a step (`geometry_update` per entity).*
  - `entity_update` with `entity_operation` (`create` / `delete`, parent, name, category `group | vehicle | actor | sensor | object | geometry | route`, flags `primary | pickable | hidden_by_default`, `layer`, `display_description` with `shape none | box | vehicle | mesh_asset | axes | frustum`, extent, colour, opacity, frustum angles and range, the mesh hash, local pose)
  - `transform_update` (`transforms[]` with optional extent, `discontinuous[]`), `vehicle_state` (entity + `vehicle_state`), `entity_properties` (`set[]` with units, `removed[]`), `geometry_update` (chunks with topology, origin, positions, optional indices, normals, colours, `geometry_style`, optional `labels`, and `clear`)
  - `world_tiles` (02 §6.7: `anchors[]` with `anchor_to_run`, `tiles[]` with LOD hashes, origin and bounds, `sun`)
  - `timeline_event` (02 §6.8: the 11 kinds, `host_id`, `entity`, `other`, `name`, `message`)
  - the stream's fixed order within a step (02 §6) as a `constexpr` table, for the publishers' and the Workbench's checks
- [x] Helpers with no scene types: `validate(const transform_update&)` (every `discontinuous` id is in `transforms`), `validate(const entity_update&)` (parents before children, vehicles are roots: a non-root vehicle is a `protocol_error`, 02 §6.2). *As implemented: in `lib/avis/network/protocol/scene_stream.cpp`, giving `protocol_error_kind::invalid_value`. "Parents before children" is checked within the message: a parent created later in the same message is an error; a parent from an earlier step can't be known here and is the Workbench's check. Creating entity 0 or an entity as its own parent is refused too.*
- [x] `protocol/diagnostics.h`: `world_status` (02 §5.11: state, step, phase, elapsed, `waiting_for[]` with host, phase, heartbeat age and debug mode, published counts and bytes), `log_record` (02 §5.12, with `step_index` or none), `telemetry` (named counters). *As implemented: `world_state` has the eight states of 02 §7.1 (`run`'s sub-states flattened). `log_record` has its own `log_level` (`avis::log_level` without `off`, same order), since `avis/log.h` pulls in spdlog; `step_index` is `no_step` (`u64` max) for none, with `has_step()`. `telemetry` is `{ timestamp_ns, counters[] { name, value f64 } }`. `host_status` comes with 13.12.*

**Tests** (`test_protocol_scene_stream.cpp`, `[network][unit]`):
- [x] Round trips for every message with every optional field populated and empty. *As implemented: each message is framed, decoded and framed again, and the two frames must be identical; the diagnostics are covered in the same file. Undeclared flag bits and states are refused both ways.*
- [x] `entity_id` packing: the World's ids have source 0 and host index 0; a host's have source 1 and its index.
- [x] `validate` rejects a `discontinuous` id not in `transforms`, a child before its parent, a non-root vehicle.
- [x] A 32 MiB `geometry_update` encodes, and 32 MiB + 1 fails with `payload_too_large`. *As implemented: a payload of exactly 32 MiB encodes and decodes.*

## 13.11 Workbench ↔ World and Workbench ↔ host catalogues
02 §5.2–§5.10.

- [x] `protocol/world/discovery.h`: `world_describe_request`, `world_describe_reply` (02 §5.2: ids, versions, `binding`, `worlds[]` with `world_entry` — id, name, manifest hash, extent, capabilities, routes, spawns, recorded time, main drive — `datum`, `sensor_models[]` with `sensor_model_info` (02a §4.2), `world_services[]`, `privileged_requests[]`, `gpu` with adapter name and feature flags, `debug_mode`); `connect_request` (`session_id`, versions, and for hosts `as_host_id`), `connect_reply` (`ok | busy | version_mismatch`), `disconnect_request`, `disconnect_reply`. The connect and disconnect types are shared with the host catalogue through a common header in `protocol/`. *As implemented: the common header is `protocol/connection.h`, with templates over the message type (`basic_describe_request`, `basic_connect_request`, `basic_connect_reply`, `basic_empty_request`, `basic_status_reply`) and `binding`, `debug_mode_info`; each catalogue names its instances (`world::connect_request`, `host::connect_request`, …), since the frame's version comes from the type's range. `as_host_id` is empty for a World. The messages are in `avis::network::protocol::world` without the `world_` prefix (`world::describe_reply`, `world::load_request`). `world_entry`'s routes and spawns are names, its `manifest_hash` the hex text the world setup pins, its extent the level-16 cells and a WGS84 box (latitude, longitude). `datum` is the shared one (the ellipsoid is always WGS84). `gpu` is the adapter name and a bit set of the present features (`shader_model_6_6`, `bindless_tier_3`, `enhanced_barriers`, `raytracing_1_1`) with `supported()`. `sensor_model_info` needed `protocol/world_host/sensors.h` now: it holds `sensor_kind`, `pose_binding`, `world_content`, `sensor_model_info`, `camera_model` and `camera_calibration` (pinhole with k1–k3, p1, p2; mei with ξ), and 13.12 adds the rest.*
- [x] `protocol/world/control.h`: `world_load_request` (02 §5.5: scenario name, world setup YAML, timestep, seed, optional duration, optional sun override, `hosts[]` with id, index, spawn, route, visibility group, debug mode), `world_load_reply` (status `ok | world_not_found | invalid_setup | spawn_not_found | route_not_found | gpu_unsupported | load_failed`, diagnostics, effective setup, `run_frame`, `step_count`, `hosts[]` with vehicle entity and initial state); `step_request`, `step_result` (02 §5.6: status of 9 values, `fault`, `sources[]`, `sensor_ranges[]`, `timings[]`); `unload_request`, `unload_reply`. *As implemented: `sun_override` is `{ azimuth, elevation (rad), illuminance (lux) }` as in the scenario (04 §2.2). A `sources[]` entry and a `timings[]` process name the source by host id, empty for the World, like `fault.host_id`. `fault` is always on the wire, empty when the status is `ok`. 02 gives no values for the `disconnect` and `unload` statuses: they are `reply_status` `ok | failed` with a message (see Open points).*
- [x] `protocol/world/asset.h`: the `asset` request is the key itself; the reply is the raw stored file (02 §5.10), so only a thin `asset_reply` wrapper with the framing header. *As implemented: the payload is the file's bytes with no count, so `payload_size` is the file's length and nothing can be appended to the message.*
- [x] `protocol/host/discovery.h`: `host_describe_request`, `host_describe_reply` (02 §5.3: ids, versions including `world_host_api`, `build_id`, binding, `models[]` with name, version, description and schema text, `debug_mode`).
- [x] `protocol/host/control.h`: `host_load_request` (02 §5.8: host setup YAML, `contact_mesh`, optional `display_model`, world id, host index, seed, timestep, step count, run frame, vehicle entity, initial state, route, enabled layers; bulk-request class), `host_load_reply` (status `ok | model_not_found | invalid_parameters | invalid_setup | world_refused | load_failed`, diagnostics, effective parameters, `sensors[]` with name, id, key, kind, model, effective parameters, calibration, `privileged[]`), `host_unload_*`, `layers_request` / `layers_reply` (02 §5.9). *As implemented: in `avis::network::protocol::host`. The meshes are `std::vector<std::uint8_t>`, one bulk block each. A loaded sensor's `calibration` is optional (cameras only). `layers_reply`'s status is `reply_status`.*
- [x] Each struct has one `serialize(view)` following 02's field order and a `static constexpr message_type type`. Status enums mirror 02 exactly; readers reject unknown values with `invalid_value` (see Open points).

**Tests** (`test_protocol_world.cpp`, `test_protocol_host.cpp`, `[network][unit]`):
- [x] A round trip for every message with every optional and vector field populated and empty. *As implemented: with the helper `tests/helpers/protocol_round_trip.h` (frame, decode, frame again, identical bytes), and both load replies with every status.*
- [x] Golden bytes for `step_request`, `step_result` with two sources and a sensor range, and `connect_reply`, checked in as hex. *As implemented: header included, in commented groups, in `test_protocol_world.cpp`.*
- [x] A `world_describe_reply` with 20 worlds of 50 routes and spawns each, and 10 sensor models with schemas, stays under 1 MiB. A `host_load_request` with a 31 MiB contact mesh fits; 33 MiB fails.

## 13.12 World ↔ host catalogue, sensor payloads, QOI
02a §3–§9.

- [ ] `protocol/world_host/lockstep.h`: `advance_request`, `advance_reply` (status `ok | host_fault | out_of_order`, fault message, `vehicle_state`, `request_count`, timings), `observe_request` (`sensor_ranges[]`, `contacts[]` with other, type `obstacle | kerb | actor | vehicle`, depth, point, `on_drivable`), `observe_reply` (status, fault message, `stream_first`, `stream_end`, `request_count`, timings), `host_status` (02a §3.4).
- [ ] `protocol/world_host/registration.h`: `register_vehicle_request` (host id, API version, contact mesh, optional display model, privileged switches; bulk-request class), `register_vehicle_reply` (status `ok | version_mismatch | not_expected | invalid_mesh`, vehicle entity, diagnostics); `subscribe_request` (`sensors[]` with name, kind, model, `pose_binding`, mount, rate, phase, `kind_parameters` per kind, parameters YAML), `subscribe_reply` (per sensor id, key, effective parameters, calibration, diagnostics; or a refusal).
- [ ] `protocol/world_host/sensors.h`: `sensor_kind { camera, lidar, gnss_imu }`, `pose_binding`, `sensor_model_info` (02a §4.2), `camera_calibration` (`pinhole` with Brown–Conrady, `mei`), `camera_kind_parameters` (width, height, format, encoding, calibration, `max_distance`, `see_own_vehicle`), `lidar_kind_parameters` (encoding, channel mask, `see_own_vehicle`).
- [ ] `protocol/world_host/sensor_payloads.h`: `sensor_sample_header` (02a §5.1: sensor id, kind, model, step, capture time, optional end time, sensor pose, status `ok | no_data | degraded | unavailable`, message), then one payload per kind:
  - `camera_image` (width, height, format `rgb8 | rgba8 | gray8 | depth_f32 | label_u16`, encoding `raw | qoi | png | jpeg`, row stride, bytes, calibration), with `decode_pixels(camera_image) → result<decoded_image>` for `raw` and `qoi` (PNG and JPEG are decoded by the consumer with WIC; see Open points)
  - `lidar_points` (encoding `float32 | quantized16` with scale, default 5 mm; positions; optional `intensity` u8, `ring` u8, `color`, `time_offset` i32, `label` u16 as bulk blocks in bit order), with `decode_positions` and `channel(kind)`
  - `gnss_imu_record` (02a §4.1: WGS84 and run-frame position, velocity, attitude, compass heading, angular rates, specific force, accuracies, fix type, optional raw sub-records)
- [ ] `protocol/world_host/world_services.h`: `world_info_request` / `_reply` (02a §6.2: name, provenance, run frame, datum, quadtree levels, extent, class table with flags and slope limit, `h_up`, `h_down`, material table, per-tile accuracy), `ground_request` (points or a corridor), `ground_reply` (per point height, normal, class, material, drivable, or `no_ground`; for a corridor: tile handles), `route_request` (name, `timed`), `route_reply` (points, speed hints, length, optional timed poses; bulk-reply class when timed). Every request carries `host_id`, `step_index`, `request_index` in a common prefix.
- [ ] `protocol/world_host/privileged.h`: `world_geometry_request` (region: circle or corridor, class filter, LOD, known keys), `world_geometry_reply` (tile handles, `anchor_to_run` per anchor cell), `tile_payload` (02a §7.2: positions, indices, per-face class, material, filled, optional normals; bulk reply), `ideal_objects_request` (origin, range, classes, occlusion `mesh | none` with `min_visible`, frame, optional noise), `ideal_objects_reply` (step, time, effective range, `objects[]` with track id, class, box, velocity, acceleration, confidence, origin type), `ideal_objects_record` (request + answer, published on `objects/{host_id}`), and a `refused` status with a diagnostic for switched-off requests.
- [ ] `protocol/world_host/capture.h`: `capture_request` (kind, model, world pose, kind and model parameters, `recorded_frame`), `capture_reply` (header, `capture_id`, keys).
- [ ] `network/qoi.h` and `qoi.cpp`: `qoi_encode(rgb8 or rgba8 pixels, width, height, row_stride) → bytes` and `qoi_decode(bytes) → pixels`, from the one-page QOI specification, no dependency (02a §5.4). The encoder is single-threaded per image and deterministic.

**Tests** (`test_protocol_world_host.cpp`, `test_network_qoi.cpp`, `[network][unit]`):
- [ ] Round trips for every message.
- [ ] A 120,000-point `quantized16` sweep with intensity encodes to about 0.85 MB (02a §5.5, within 5%) and decodes within 2.5 mm. Channel blocks are in bit order.
- [ ] A 1408 × 376 `rgb8` raw image is ≈ 1.6 MB; its QOI encoding decodes to identical pixels, and `decode_pixels` of the raw and QOI deliveries is byte-identical (the basis of 02a §5.4's hashing rule).
- [ ] QOI against the reference test images of the specification (checked in as small fixtures under `tests/data/qoi/` with their licence), and random images of every size from 1 × 1 to 64 × 64.
- [ ] `ground_reply` with 1,000 points stays well under 1 MiB; a timed `route_reply` of 20 minutes at 10 Hz fits the bulk class.

## 13.13 Fake World, fake host, loopback protocol tests
13 §6 (protocol tests), 02 §7, 02a §3.

- [ ] `tests/helpers/network_fixture.h`: loopback sessions (Workbench, World, host) on free ports, created with the runtime fixture, plus `wait_for(predicate, timeout)`.
- [ ] `tests/helpers/fake_world.h/.cpp`, a scriptable World on its session. It implements:
  - liveliness, `describe` (configurable catalogue, debug mode, GPU flags) and `connect` (`busy` for a second session id), the session-scoped queryables and the scene, status and sensor publishers
  - 02 §7.1's state table: `loading` (with `world_status` heartbeats), `waiting_for_hosts` (`not_ready` for `step`), `ready`, `stepping` (a retry of the step in progress is **held** and answered once), `faulted`, `ended` (`end_of_data` at `step_count − 1`), deferred requests, `out_of_order`
  - a retry of `next_step − 1` returns the cached `step_result` and **re-publishes** the cached World stream messages and samples with their original sequences
  - per-step **scripts**: World stream messages and lidar samples to publish, a compute delay with heartbeats every 500 ms (including `waiting_for` a host), publishing before or after the reply, a trickle rate, going silent, dropping one message, faults (`host_fault`, `host_unresponsive`, `data_error`, `world_fault`), extra host sources with their own ranges
  - the `asset` queryable over a directory of files keyed by hash
  - unbinding when the Workbench's liveliness disappears
- [ ] `tests/helpers/fake_host.h/.cpp`, a scriptable host. Toward the **Workbench**: `describe` (a configurable model list), `connect` with `as_host_id` (session keys under the scenario id), `load`, `unload`, `layers`, `host_status`. Toward the **World**: the `advance` and `observe` queryables with 02a §3.5's caches (a repeated phase returns the cached reply and re-publishes; a phase in progress is held), `register_vehicle` and `subscribe` during its load, a scripted host scene stream per step, scripted World requests (`ground`, `ideal_objects`) with request indices, faults, silence, debug mode.
- [ ] The fakes are test helpers, not the World or the Driver Host: they reuse only the protocol types. They're the counterparts named in 13 §6: the Workbench's coordinator runs against the fake World (and, through it, fake hosts' streams); the World's host coordinator runs against fake hosts (task 19); the Driver Host's service runs against the fake World (task 20).
- [ ] Loopback tests of the protocol mechanics, with no application logic (`test_protocol_loopback.cpp`, `[network]`):
  - describe, connect, `busy` from a second session, disconnect; a host connected `as_host_id: host-a` declares its session keys and liveliness under `host-a` while its discovery keys keep its own id (A-96)
  - two fake Worlds with the same `world_id` are both seen by `describe` with different Zenoh ids (the Workbench's conflict rule, A-97, is tested in task 12)
  - World load, then hosts register and subscribe, then 10 steps: each `step_result`'s World and host ranges match the sequences received, contiguous across topics per source
  - a retry of the previous step re-publishes the same sequences; a retry of the step in progress is answered once and runs once; `out_of_order` for a skipped index
  - heartbeats arrive every 500 ms during a 3 s compute delay
  - a lidar sample over shared memory (when 13.6 enabled it) and over the heap path decodes identically
  - closing the Workbench session makes both fakes unbind within the lease

## 13.14 Docs and cleanup
- [ ] Delete `apps/driver/` and its build entries (it isn't built, 13 §2.1.1); grep for remaining includes.
- [ ] A grep check (in `tests/CMakeLists.txt`, like task 11.23's) that nothing under `protocol/world_host/` includes `protocol/world/` or `protocol/host/`.
- [ ] Update [02](../design/02-communication.md) and [02a](../design/02a-world-host-protocol.md) wherever the implementation differs: the sender signatures, held queries, the message type ranges, the three version constants, the status-enum policy, the shared-memory spike's outcome, the Zenoh version.
- [ ] Update 99's "existing code diverges" note: `serializer.h` has moved and `apps/driver/` is gone. Update 13 §4 with the Zenoh version and the DLL copy function.
- [ ] Add rows to the [README](README.md), and an **As implemented** section here.
- [ ] Run the `[network]` tests 20 times in random order, in Debug and ASan.

## Acceptance criteria
- zenoh-c and zenoh-cpp are vendored with no download or Rust toolchain; `zenohc.dll` is deployed next to every executable; no public Avis header includes Zenoh.
- Sessions, pub/sub (with the shared-memory buffer option), liveliness, queryables (including held replies), the query sender (timeout, stop) and scouting work on loopback, and senders complete on the IO context.
- The serializer and framing match 02 §4 byte for byte, check each message class's limit, reject malformed input without crashing or over-allocating, and are forward-compatible.
- Every message of 02 §5, §6 and 02a round-trips; the lidar and image payloads meet 02a §5.5's sizes; QOI is lossless and raw and QOI deliveries decode to identical pixels.
- The fake World and fake host implement 02 §7.1's and 02a §3.5–§3.6's ordering, retry, hold and cache rules, and the loopback tests pass.
- The shared-memory spike's outcome is recorded.
- All tests pass in Debug, Release and ASan.

## Open points
- **Zenoh version and features.** The latest zenoh-c / zenoh-cpp 1.x at vendoring time. Whether the prebuilt Windows package includes shared memory decides 13.6; if no prebuilt has it, building zenoh-c needs a Rust toolchain, which 13 §4 rules out for now. Recommended: vendor the prebuilt package either way and leave shared memory off if it lacks the feature. *Settled in 13.6:* 1.10.2's package has the feature and it works on Windows (02 §2.1 has the numbers).
- **Zenoh's transport-level shared memory (found in 13.6).** Zenoh 1.x can also move large *heap* payloads through a shared-memory pool of its own, between peers that both have shared memory enabled (`transport/shared_memory/transport_optimization`). Avis leaves Zenoh's default for it. The spike measured the explicit path (`allocate`) against sessions with shared memory off. Recommended: check in task 21 whether the transport optimisation pays off for heap fallbacks, or whether to turn it off and save its pool.
- **Sender signatures.** 02 §1 writes `sender_of<result<T>>`. Proposed: values on `set_value`, errors on `set_error`, as the IO layer does; 02 §1 is updated.
- **Unknown enum values.** Strict rejection (`invalid_value`, recommended) or an "unknown" mapping. Strict is safer for lockstep; a new status value then needs a minor-version check by the reader.
- **`session::connect` (found in 13.2).** Zenoh 1.10 can't add endpoints to an open session: there's no runtime connect in zenoh-c, and a put to the admin space's `connect/endpoints` is refused ("updating config is only supported for keys starting with `plugins/`"). As implemented, `connect(locators, timeout)` *confirms* a link to one of a node's locators and fails with a new kind, `network_error_kind::connect_failed`, when none appears in time; the link itself comes from the session's own scouting autoconnect or its configured `connect` endpoints. So the Workbench keeps Zenoh's default `autoconnect` (it connects to every World and host it hears, and binding stays at the Avis level), while Worlds and hosts set `autoconnect: []`. `scouting.multicast.autoconnect` is applied to gossip too, so two Worlds don't connect through the Workbench. *Settled in 13.5:* the scouting tests confirm this on loopback (a World with `autoconnect: []` is found and linked by a Workbench with the default, and two Worlds stay apart). To record in 02 §2 (13.14).
- **Local peer detection.** 02a §5.4 has the World choose `raw` or `qoi` "from whether the host's session peer is local". Zenoh exposes the peer's locators; a locator on a loopback or own-machine address counts as local. Recommended: `session::is_local_peer` from the transport's locators, with a test on loopback; a `world.yaml` override if it misjudges a setup.
- **PNG and JPEG in `decode_pixels`.** Recorded frames are PNG (`recorded_frames`) and a host may ask for JPEG. Decoding them needs WIC, which `AVIS_LIB` already uses in `avis::scene`. Recommended: `decode_pixels` handles `raw` and `qoi` only; PNG/JPEG consumers (the Workbench's camera panels, a model) call the scene's WIC decoder.
- **Multicast in CI.** Scouting tests are tagged `[scouting]` and skip when no hello comes back from the test's own session.
- **Query consolidation (found in 13.4).** `session::query` turns Zenoh's reply consolidation off, so each reply is delivered as it arrives and the sender takes the first. A query on a pattern that several queryables answer (`describe` on `avis/world/*/rpc/describe`) therefore completes with whichever replies first. The Workbench's discovery needs every reply, which wants a collecting variant, for example a `query_all` that completes with every reply at the query's end. Recommended: add it with the Workbench's discovery (task 12 Part B) and record it in 02 §1 (13.14).
- **The version of a host's scene stream (found in 13.8).** The header's version comes from the message type's range, so a host's scene stream and diagnostics carry `workbench_world_protocol`, not `workbench_host_protocol`. Both are {1, 0} and built from the same library, so nothing differs today. Recommended: keep it so and record it in 02 §4 (13.14); if the two versions ever diverge, the scene stream gets its own version pair instead.
- **Statuses of `disconnect`, `unload` and `layers` (found in 13.11).** 02 §5.4, §5.7–§5.9 give these replies a `status` without values. As implemented: `reply_status` `ok | failed`, with a message. Recommended: keep it and write the values into 02 (13.14); a request in the wrong state isn't an error for any of them (02 §7.1: `unload` in `unbound` is an `ok` no-op).
- **The `sun` of `world_tiles` (found in 13.10).** 02 §6.7 gives the sun as "the run's sun direction and colour" without types. As implemented: a unit direction towards the sun in the run frame and a linear-RGB colour, both `f32x3`. Recommended: confirm with the Workbench's lighting (task 12) and write the types into 02 §6.7 (13.14); an intensity, if needed, is appended as a minor addition.
- **Payload copies.** A fragmented payload is copied into one buffer by the subscriber view. A slice-aware reader can come later if profiling shows large lidar sweeps copied twice.
