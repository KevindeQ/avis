# 10 — Render Graph

## Code placement

| Feature | Namespace | CMake target | Location |
|---|---|---|---|
| Render graph (`render_graph`, `render_pass_builder`, `view_scope`, compiler, executor) | `avis::graphics` | `AVIS_LIB` | `include/avis/graphics/render_graph.h`, `render_pass_builder.h`, `view_scope.h`, `detail/render_pass_storage.h`, `detail/render_graph_execute_sender.h`; `lib/avis/graphics/render_graph*.cpp`, private `render_graph_tables.h`, `render_graph_compiler.h/.cpp`, `render_graph_executor.h/.cpp` |
| Virtual resources (`resource`, `texture`, `buffer`) and their descriptions | `avis::graphics` | `AVIS_LIB` | `include/avis/graphics/resource.h`, `texture.h`, `buffer.h` |
| Pass contexts (`graphics_pass_context`, `compute_pass_context`, `copy_pass_context`) | `avis::graphics` | `AVIS_LIB` | `include/avis/graphics/pass_context.h` |
| Resource bag (virtual → physical mapping) | `avis::graphics` | `AVIS_LIB` | `include/avis/graphics/resource_bag.h` |
| Per-frame linear arena | `avis::graphics` | `AVIS_LIB` | `include/avis/graphics/linear_arena.h` |
| Transient resource pool | `avis::graphics` | `AVIS_LIB` | `include/avis/graphics/transient_resource_pool.h` |
| Debug information (§9) | `avis::graphics` | `AVIS_LIB` | `include/avis/graphics/graph_debug_information.h` |

## 1. Requirements (from idea.md)
- Groups render, compute and copy commands into **render passes**. Compute and copy passes are first-class.
- **Rebuilt every frame.**
- Three phases:
  1. **Build:** passes declare created resources, inputs (reads of earlier outputs) and outputs. Resources are **virtual**. **External resources can be imported.**
  2. **Compile:** **cull** unreferenced passes, determine **execution order**, **resource lifetimes**, **state transitions**, and **resource aliasing / transient memory pooling**.
  3. **Execute:** bind virtual resources to **concrete GPU resources** and run the passes.
- **Multi-view** support.
- From the RHI: use **async compute** and the **copy queue**, and support **multi-threaded recording**.

Namespace `avis::graphics`. The graph depends only on the public RHI API ([09](09-rhi.md)).

### 1.1 Relation to the existing code
A render pass prototype in `include/avis/graphics/` (`render_pipeline`, `render_pass`, `render_pass_builder`, `resource`, `resource_bag`, `texture_descriptor`) was the starting point; task 9 replaced it (A-38). This design keeps its main ideas and fills in the rest:

| Kept from the prototype | How it appears in this design |
|---|---|
| Typed pass data plus lambda captures | `PassData` struct, setup lambda and execute lambda (§3) |
| **One add function per pass type** (`add_graphics_pass`, `add_compute_pass`, `add_copy_pass`) | The pass type is part of the function name, which fixes the context type passed to the execute lambda at compile time (§3.1) |
| **Setup lambda runs inside the add call** (`configure_render_pass`) | Setup runs synchronously inside `add_*_pass`, on the calling thread, with no task spawning (§3.3) |
| **`resource_bag`** passed to the execute lambda | Maps virtual resources to RHI resources, bindless indices and views at execution time (§3.4) |
| `resource` as the virtual resource type | `resource` stays the common base. Typed `texture` and `buffer` handles derive from it (§2). |
| Fixed-size inline pass-data storage (64-byte `aligned_storage`) | Replaced by the per-frame **`linear_arena`** (§3.5). Pass data of any size gets a stable address, which also fixes the prototype's "return by copy" TODO: `add_*_pass` returns a reference. |

The prototype's `render_pipeline` class becomes **`render_graph`**. The name avoids confusion with RHI pipeline state objects (`graphics_pipeline_handle`). `texture_descriptor` becomes `texture_description`, following the naming guideline ([13 §9.2](13-build-and-quality.md#92-no-abbreviations-in-names)) and avoiding confusion with D3D12 descriptors.

## 2. Concepts

| Concept | Description |
|---|---|
| `render_graph` | Per-frame container: passes, virtual resources, compiled schedule |
| `render_pass` | A node with a name, `pass_type` (`graphics`, `compute`, `copy`), queue preference, pass data and an execute callback |
| Virtual resource | `texture` / `buffer` (both derived from `resource`): a typed handle (index + version) into the graph's resource table. Not an RHI resource: it's bound to one only during execution, through the `resource_bag`. |
| Resource version | Every write produces a new version of the handle. Reads refer to a specific version. This gives SSA-like dependencies and catches write-after-write mistakes. |
| Transient resource | Created by a pass inside the graph. Lifetime is limited to the frame and eligible for aliasing. |
| Imported resource | An external RHI resource (persistent history buffers, shared output texture, uploaded meshes). Not aliased. Has initial and final access states. |
| `resource_bag` | Read-only mapping from virtual resources to physical RHI resources for the current frame (§3.4) |
| Pass context | `graphics_pass_context`, `compute_pass_context` or `copy_pass_context`: the command list view and frame services for one pass (§3.1) |
| `linear_arena` | Per-frame bump allocator for pass data, callbacks and graph bookkeeping (§3.5) |
| View scope | A named sub-scope for one camera view. Resource names are qualified per view (§8). |
| Side-effect pass | A pass that may not be culled, because it writes to an imported resource or is flagged with side effects |

## 3. API

### 3.1 Building

```cpp
namespace avis::graphics
{
    enum class pass_type : std::uint8_t { graphics, compute, copy };
    enum class compute_queue_hint : std::uint8_t { graphics, async_compute };

    // The last submission of each queue the graph submitted to in one frame (at most one per queue), for end_frame.
    // A graphics point alone wouldn't cover async compute work that no later graphics batch waits on.
    struct submitted_frame
    {
        std::array<rhi::synchronization_point, 3> points{};
        std::uint32_t count = 0;
        std::span<const rhi::synchronization_point> last_submissions() const noexcept { return { points.data(), count }; }
    };

    // The application maps render.async_compute and render.graph_aliasing onto it, with the device's capabilities
    struct render_graph_configuration
    {
        bool async_compute = true;                          // async_compute hints go to the compute queue
        bool aliasing = true;                               // transient resources share heap memory (§6.4)
        std::uint32_t passes_per_group_without_timings = 4; // recording group size without GPU timings (§7)
        double group_target_milliseconds = 1.0;             // recording group size from GPU timings (§7)
    };

    // virtual resources: handles into the graph's resource table, valid for one frame. Debug builds also carry the
    // graph's frame serial, so a handle kept from an earlier frame fails a debug check instead of looking valid.
    class resource
    {
    public:
        std::uint32_t index() const noexcept;
        std::uint32_t version() const noexcept;
        bool valid() const noexcept;
    };
    class texture : public resource {};
    class buffer : public resource {};

    // execute callback signatures; the context type is fixed by the add function
    template<typename PassData>
    using graphics_execute = void(const PassData& data, const resource_bag& resources, graphics_pass_context& context);
    template<typename PassData>
    using compute_execute = void(const PassData& data, const resource_bag& resources, compute_pass_context& context);
    template<typename PassData>
    using copy_execute = void(const PassData& data, const resource_bag& resources, copy_pass_context& context);

    class render_graph
    {
    public:
        // The RHI views it uses (09 §4.3, D-96): resource queries for the bag, acquiring lists, submitting per queue.
        // The frame scheduler (17 §4) provides the frame's constants (allocate_constants) and the views of transient
        // resources (create_frame_srv/uav), both for the token passed to execute.
        // With a profiler (17 §6), every pass is timed and recording groups are sized from the timings (§7).
        render_graph(rhi::resources resources, rhi::command_lists command_lists,
                     rhi::queue<rhi::queue_type::graphics> graphics_queue,
                     rhi::queue<rhi::queue_type::compute> compute_queue,
                     rhi::queue<rhi::queue_type::copy> copy_queue,
                     transient_resource_pool& pool,
                     frame_scheduler& frames,
                     gpu_profiler* profiler = nullptr,
                     const render_graph_configuration& configuration = {});

        // setup runs immediately, inside the call; the returned reference stays valid until the next reset()
        template<typename PassData, std::invocable<render_pass_builder&, PassData&> Setup,
                 std::invocable<const PassData&, const resource_bag&, graphics_pass_context&> Execute>
        const PassData& add_graphics_pass(std::string_view name, Setup&& setup, Execute&& execute);

        template<typename PassData, std::invocable<render_pass_builder&, PassData&> Setup,
                 std::invocable<const PassData&, const resource_bag&, compute_pass_context&> Execute>
        const PassData& add_compute_pass(std::string_view name, Setup&& setup, Execute&& execute,
                                         compute_queue_hint queue = compute_queue_hint::graphics);

        template<typename PassData, std::invocable<render_pass_builder&, PassData&> Setup,
                 std::invocable<const PassData&, const resource_bag&, copy_pass_context&> Execute>
        const PassData& add_copy_pass(std::string_view name, Setup&& setup, Execute&& execute);

        // ready_after: the copy-queue point the resource's data arrives with, for example the upload queue flush
        // that carried it (17 §7). The first batch that uses the resource waits on it (§7).
        texture import_texture(std::string_view name, rhi::texture_handle texture,
                               rhi::access_state initial, rhi::access_state final,
                               std::optional<rhi::synchronization_point> ready_after = {});
        buffer import_buffer(std::string_view name, rhi::buffer_handle buffer,
                             rhi::access_state initial, rhi::access_state final,
                             std::optional<rhi::synchronization_point> ready_after = {});

        view_scope begin_view(std::string_view view_name);      // RAII; qualifies names (§8.1)
        view_scope begin_view(std::string_view view_name, texture_extent view_size);
        // what view_relative sizes resolve against outside a scope, and in scopes begun without a size
        void set_view_size(texture_extent view_size) noexcept;

        void reset();                                           // start a new frame: clears passes, resets the arena
        void compile();
        // records (bulk on the parallel scheduler) and submits; completes with the last submission of every queue
        // the graph submitted to (§7), all of which end_frame needs
        render_graph_execute_sender execute(const frame_token& frame) noexcept;   // sender_of<submitted_frame>

        const graph_debug_information& debug_information() const noexcept;   // resources/passes for the debug UI (§9)
    };

    class render_pass_builder
    {
    public:
        texture create_texture(std::string_view name, const texture_description& description);
        buffer create_buffer(std::string_view name, const buffer_description& description);

        texture read(texture input, texture_read usage, subresource_range range = all_subresources);
        texture write(texture output, texture_write usage, subresource_range range = all_subresources,
                      write_flags flags = write_flags::none);   // needs_clear: §6.4 step 5
        buffer read(buffer input, buffer_read usage);
        buffer write(buffer output, buffer_write usage);

        // the debug view's read of the selected resource (§9): a read that also keeps it out of aliasing
        texture read_for_debug(texture input, texture_read usage, subresource_range range = all_subresources);
        buffer read_for_debug(buffer input, buffer_read usage);

        void set_side_effects();                                // never cull
        void set_render_area(std::uint32_t width, std::uint32_t height);
    };
}
```

- `texture_read`: `srv_pixel`, `srv_compute`, `depth_read`, `copy_source`. `texture_write`: `render_target`, `depth_write`, `uav`, `copy_destination`. `buffer_read`: `srv_pixel`, `srv_compute`, `indirect_arguments`, `copy_source`, plus `srv_graphics` (vertex and pixel shaders) and `index_and_srv_graphics` (an index buffer the shaders also read), added for the scene renderer's vertex pulling (task 11.10). `buffer_write`: `uav`, `copy_destination`.
- `texture_description` supports **relative sizes** (`size_mode::view_relative`, scale 0.5 for half-resolution GTAO), so passes declare sizes independently of the output resolution. A relative size resolves when the texture is created, against the open view scope's size (`begin_view(name, view_size)`) or the graph's (`set_view_size`).
- The description carries no RHI usages: compile derives them (render target, depth stencil, shader resource, unordered access, copy) from the declared accesses.
- **Why a function per pass type:** the context type passed to the execute lambda is fixed at compile time, so a compute pass can never call `draw()`:

| Add function | Execute receives | Recorder in the context | Queue |
|---|---|---|---|
| `add_graphics_pass` | `graphics_pass_context&` | `rhi::graphics_recorder` | graphics |
| `add_compute_pass` | `compute_pass_context&` | `rhi::compute_recorder` | compute when hinted `async_compute` and enabled, otherwise graphics |
| `add_copy_pass` | `copy_pass_context&` | `rhi::copy_recorder` | copy when eligible ([§6.2](#62-scheduling-and-queue-assignment)), otherwise graphics |

  A pass only ever gets a **recorder** (`rhi::command_recorder<Queue>`, [09 §7](09-rhi.md#7-command-lists-and-recorders-rhicommand_listh), D-92), never the owning list: the graph keeps the `rhi::command_list`s and submits them (§7), so no pass can submit or discard one. When a compute or copy pass runs on the graphics queue, its recorder is cut from the graphics list with `narrow()`. The pass sees the same type and only compute (or copy) operations, whichever queue it lands on; only `recorder().submission_queue()` tells them apart.

```cpp
namespace avis::graphics
{
    class graphics_pass_context
    {
    public:
        rhi::graphics_recorder& recorder() noexcept;                         // valid during execute only
        rhi::gpu_address allocate_constants(std::span<const std::byte> data);   // frame_scheduler::write_frame_constants (17 §4)
        template<typename T> rhi::gpu_address allocate_constants(const T& value);
        std::uint32_t render_width() const noexcept;
        std::uint32_t render_height() const noexcept;
    };
    // compute_pass_context and copy_pass_context have the same shape with
    // rhi::compute_recorder / rhi::copy_recorder (copy contexts have no constant allocation)
}
```

### 3.2 Example: one pass

```cpp
struct gtao_data
{
    texture depth_mips;
    texture normals;
    texture ambient_occlusion;
};

const gtao_data& gtao = graph.add_compute_pass<gtao_data>("gtao",
    [&](render_pass_builder& builder, gtao_data& data)
    {
        data.depth_mips = builder.read(linearize.depth_mips, texture_read::srv_compute);
        data.normals = builder.read(gbuffer.normal, texture_read::srv_compute);
        texture raw = builder.create_texture("ao_raw", { .size = half_resolution, .format = rhi::format::r8_unorm });
        data.ambient_occlusion = builder.write(raw, texture_write::uav);
    },
    [=](const gtao_data& data, const resource_bag& resources, compute_pass_context& context)
    {
        rhi::compute_recorder& recorder = context.recorder();
        recorder.set_pipeline(pipelines.gtao_main);
        // the standard signature's helpers over the RHI's generic root calls (18 §9)
        binding_layout::push_draw_constants(recorder, pack(resources.srv(data.depth_mips),
                                                           resources.srv(data.normals),
                                                           resources.uav(data.ambient_occlusion)));
        binding_layout::set_pass_constants(recorder, context.allocate_constants(gtao_parameters));
        recorder.dispatch(divide_up(resources.width(data.ambient_occlusion), 8),
                          divide_up(resources.height(data.ambient_occlusion), 8),
                          1);
    },
    compute_queue_hint::async_compute);
```

### 3.3 Rules for setup and execute
- **Setup runs inside `add_*_pass`**, synchronously on the calling thread, before the call returns. No task is spawned, and setup lambdas run in declaration order. That keeps build overhead minimal and lets later passes read the returned `PassData` right away.
- Setup must only declare resources through the builder and fill `PassData`. It records no GPU commands.
- Execute lambdas run during execution, **possibly in parallel on parallel workers** (§7). They may only touch their context, the `resource_bag`, the pass data and data captured by value or const reference.
- `PassData` and both callables are stored in the graph's `linear_arena` (§3.5), so they have stable addresses until the next `reset()`. `PassData` must be default-constructible. It may have a non-trivial destructor (the arena runs it).

### 3.4 Resource bag
The `resource_bag` is the execution-time mapping from virtual resources to physical ones. The executor fills it in the materialise step (§7), and passes see it read-only:

```cpp
namespace avis::graphics
{
    class resource_bag
    {
    public:
        // physical resources
        rhi::texture_handle texture_handle(texture resource) const;
        rhi::buffer_handle buffer_handle(buffer resource) const;
        rhi::gpu_address gpu_address(buffer resource) const;

        // bindless indices (the frame context's descriptor range for transient resources, 17 §4; persistent ones for imports)
        rhi::bindless_index srv(texture resource) const;
        rhi::bindless_index uav(texture resource, std::uint32_t mip = 0) const;
        rhi::bindless_index srv(buffer resource) const;
        rhi::bindless_index uav(buffer resource) const;

        // render target / depth views for set_render_targets
        rhi::texture_view render_target_view(texture resource, std::uint32_t mip = 0, std::uint32_t layer = 0) const;
        rhi::texture_view depth_stencil_view(texture resource) const;

        // resolved description (relative sizes already applied)
        std::uint32_t width(texture resource) const;
        std::uint32_t height(texture resource) const;
        const texture_description& description(texture resource) const;
        const buffer_description& description(buffer resource) const;
    };
}
```

- Lookups are O(1): flat arrays indexed by the virtual resource index, allocated in the `linear_arena`.
- A pass may only look up resources it declared in its setup. Debug builds check this against the pass's declared read/write set and assert on undeclared access, which catches missing dependencies early. The executor sets the pass being recorded per thread (a `thread_local`) for the check.
- The bag is immutable during recording, so parallel recording groups share it without locks.

### 3.5 Per-frame linear arena (`linear_arena`)
A separate class used by the render graph for everything that lives for exactly one frame: pass nodes, `PassData`, type-erased execute callables, resource tables, the `resource_bag` arrays, and compiler scratch data.

```cpp
namespace avis::graphics
{
    struct linear_arena_configuration
    {
        std::size_t block_size = 256 * 1024;           // bytes per block
        std::size_t maximum_retained_blocks = 64;      // blocks kept across resets (16 MiB)
    };

    class linear_arena
    {
    public:
        explicit linear_arena(const linear_arena_configuration& configuration = {});
        ~linear_arena();                               // runs pending destructors, frees all blocks
        linear_arena(const linear_arena&) = delete;
        linear_arena& operator=(const linear_arena&) = delete;

        // raw allocation; never returns nullptr (throws std::bad_alloc only if the OS is out of memory)
        void* allocate(std::size_t size, std::size_t alignment = alignof(std::max_align_t));

        // constructs T in the arena; registers ~T for reset() unless T is trivially destructible
        template<typename T, typename... Arguments>
        T& create(Arguments&&... arguments);

        // uninitialised array of trivially-copyable T
        template<typename T>
        std::span<T> allocate_array(std::size_t count);

        // runs registered destructors in reverse creation order, then rewinds to the first block
        void reset() noexcept;

        std::size_t bytes_used() const noexcept;       // statistics for the debug overlay
        std::size_t bytes_reserved() const noexcept;
    };

    // std-compatible allocator so containers (std::vector, …) can use the arena
    template<typename T>
    class arena_allocator
    {
    public:
        using value_type = T;
        explicit arena_allocator(linear_arena& arena) noexcept;
        T* allocate(std::size_t count);
        void deallocate(T* pointer, std::size_t count) noexcept;   // no-op; memory returns on reset()
    };
}
```

| Aspect | Design |
|---|---|
| Storage | A list of fixed-size blocks (default 256 KiB). Allocation bumps an offset inside the current block, with alignment padding. Requests larger than half a block get a dedicated block of their own size. |
| Destructors | `create<T>` pushes a small destructor record (pointer + `void(*)(void*)`) onto an intrusive list *inside the arena* when `T` isn't trivially destructible. `reset()` walks the list in reverse. This is what lets `PassData` and lambdas with non-trivial captures live in the arena. |
| Reset | `render_graph::reset()` calls `linear_arena::reset()` at the start of each frame's build. Blocks are kept, up to `maximum_retained_blocks`, so a steady-state frame doesn't allocate from the OS at all. Blocks beyond the limit are released. |
| Access | `render_graph::arena()` hands it to the graph's users for other per-frame data that the passes read, such as the renderer's draw lists ([11 §4.4](11-renderer.md#44-pipeline-sets-and-draw-records)). That data shares the arena's lifetime and is reset with it. |
| Lifetime | One arena per `render_graph`. The frame chain is strictly sequential ([17 §4](17-graphics-frames-and-transfers.md#4-graphicsframe_schedulerh)): frame *N+1*'s build starts only after frame *N*'s recording has finished, so the arena can be reset safely. The GPU never reads arena memory. |
| Threading | Not thread-safe. Allocation happens only during build and compile, which run on one thread. During parallel recording the arena is read-only, apart from per-group scratch blocks reserved before the `bulk` starts. |
| Type-erased callbacks | Execute lambdas are stored with `create<Lambda>` plus a function-pointer trampoline (`void(*)(const void* callable, const void* data, const resource_bag&, context&)`). No `std::function` and no heap allocation per pass. |

### 3.6 Complete minimal frame
An extremely simple but complete frame: clear a transient color target, draw a full-screen triangle into it, and copy the result into an imported output texture (for example, a slot of the shared texture ring). It shows every step from frame acquisition to `end_frame`:

```cpp
#include "avis/graphics/frame_scheduler.h"
#include "avis/graphics/render_graph.h"
#include "avis/runtime.h"

namespace graphics = avis::graphics;
namespace rhi = avis::rhi;

struct triangle_data
{
    graphics::texture color;
};

struct present_data
{
    graphics::texture source;
    graphics::texture output;
};

// builds, compiles and executes one frame; completes when the frame is submitted
auto render_one_frame(graphics::frame_scheduler& frames,                // frames left the RHI (17), D-96
                      graphics::render_graph& graph,
                      rhi::graphics_pipeline_handle triangle_pipeline,
                      rhi::texture_handle output_texture)
{
    auto parallel = stdexec::get_parallel_scheduler();

    return frames.begin_frame()                                          // completes when a frame context is free
         | stdexec::continues_on(parallel)
         | stdexec::let_value([&, triangle_pipeline, output_texture](graphics::frame_token& frame)
           {
               // ---- build ----
               graph.reset();

               graphics::texture output = graph.import_texture("output", output_texture,
                                                               rhi::access_states::common,       // initial
                                                               rhi::access_states::common);      // final

               const triangle_data& triangle = graph.add_graphics_pass<triangle_data>("triangle",
                   [&](graphics::render_pass_builder& builder, triangle_data& data)
                   {
                       graphics::texture color = builder.create_texture("color",
                           { .size = graphics::view_relative(1.0f), .format = rhi::format::rgba8_unorm });
                       data.color = builder.write(color, graphics::texture_write::render_target);
                   },
                   [triangle_pipeline](const triangle_data& data, const graphics::resource_bag& resources,
                                       graphics::graphics_pass_context& context)
                   {
                       rhi::graphics_recorder& recorder = context.recorder();
                       rhi::texture_view target = resources.render_target_view(data.color);
                       const float clear_color[4] = { 0.1f, 0.1f, 0.1f, 1.0f };
                       recorder.clear_render_target(target, clear_color);
                       recorder.set_render_targets({ &target, 1 }, std::nullopt);
                       recorder.set_viewport({ .width = static_cast<float>(context.render_width()),
                                               .height = static_cast<float>(context.render_height()) });
                       recorder.set_pipeline(triangle_pipeline);
                       recorder.draw(3);                                 // full-screen triangle from SV_VertexID
                   });

               graph.add_copy_pass<present_data>("present",
                   [&](graphics::render_pass_builder& builder, present_data& data)
                   {
                       data.source = builder.read(triangle.color, graphics::texture_read::copy_source);
                       data.output = builder.write(output, graphics::texture_write::copy_destination);
                   },
                   [](const present_data& data, const graphics::resource_bag& resources,
                      graphics::copy_pass_context& context)
                   {
                       context.recorder().copy_texture(resources.texture_handle(data.output), {},
                                                       resources.texture_handle(data.source), {});
                   });

               // ---- compile ----
               graph.compile();                                          // "present" writes an import: kept

               // ---- execute ----
               return graph.execute(frame)                               // bulk recording + submission
                    | stdexec::then([&frames, &frame](const graphics::submitted_frame& submitted)
                      {
                          frames.end_frame(std::move(frame), submitted.last_submissions());
                      });
           });
}

// usage (inside the renderer's async scope; nothing blocks):
// scope.spawn(render_one_frame(frames, graph, triangle_pipeline, shared_ring.slot(n)));
```

What happens: `triangle` writes a transient texture, and `present` reads it and writes the imported output, so neither is culled. The compiler inserts `render_target → copy_source` on `color` and `common → copy_destination → common` on `output`. The copy pass falls back to the graphics queue, because `color` isn't in `common` layout ([§6.2](#62-scheduling-and-queue-assignment)). Both passes form one recording group and one submission.

## 4. Lifecycle per frame

```mermaid
flowchart LR
    A[reset arena] --> B[build: renderer adds passes per view]
    B --> C[compile]
    C --> C1[cull]
    C1 --> C2[schedule + queue batches]
    C2 --> C3[lifetimes]
    C3 --> C4[aliasing / placement]
    C4 --> C5[barriers + cross-queue synchronization]
    C5 --> D[execute]
    D --> D1[materialise physical resources]
    D1 --> D2[parallel record]
    D2 --> D3[ordered submit per queue]
```

Rebuilding every frame keeps the renderer simple: resizes, toggling the debug view, and adding or removing views just work. Compile is designed to be cheap, below 0.2 ms for about 100 passes. Data structures are flat arrays in the frame arena, with no per-node heap allocation.

## 5. Build phase details
- Each `create_*` adds a resource entry with version 0, the producer pass, and its description. Entries live in the `linear_arena`.
- Setup runs inside `add_*_pass` (§3.3), so the build phase is just the sequence of add calls.
- `read(handle)` records an edge from `producer(handle.version)` to the current pass. `write(handle)` bumps the version, records the current pass as producer of the new version, and returns the new handle.
- Writing a resource version that has already been written raises an assertion in debug builds. The pass must use the handle returned by the previous write. So does a handle from another frame: debug builds carry the frame serial in every handle.
- Imports create version-0 entries flagged `imported`, with their initial and final states.

## 6. Compile phase

### 6.1 Culling
Reference counting, Frostbite FrameGraph style:
1. `refcount(pass)` = number of resources it writes that are read by someone, plus 1 if it has side effects or writes an imported resource.
2. Push every resource with zero readers. Pop each one, decrement its producer's refcount, and if that hits 0 (no side effects), cull the pass and decrement the refcounts of the resources it reads.
3. The result: passes whose outputs nobody consumes are removed. The debug blit pass "consumes" whichever resource is selected, which keeps its producer chain alive (§9).

### 6.2 Scheduling and queue assignment
- **Order:** declaration order is a valid topological order (reads can only name earlier versions), and the compiler keeps it. That makes behaviour predictable and debugging easier.
- **Queue assignment:** a compute pass runs on the async compute queue when its `compute_queue_hint` is `async_compute`, the capability exists, and the hint isn't overridden (`render.async_compute: false` forces everything onto graphics). `copy` passes go to the copy queue only if every resource they touch is a buffer, or a texture in `common` layout. Otherwise they fall back to graphics.
- **Batches:** consecutive passes on the same queue form a *submission batch*. A **cross-queue edge** (a producer on queue A, a consumer on queue B) makes the producer batch end with a fence signal and the consumer batch begin with a wait. So does a write, or a texture layout change, of a resource another queue used earlier, since that queue may still read it. Redundant waits are removed by transitive reduction, tracking the latest value of each foreign queue already waited on.
- Async compute work overlaps only with graphics passes **declared after** its producer that don't consume its output, because the order on each queue is the declaration order. The renderer orders its passes for this: cluster building overlaps the G-buffer, and GTAO overlaps the shadow cascades ([11 §2.3](11-renderer.md#23-pass-table)). A pass that consumes async output waits on its fence, so declaring a consumer too early serialises the queues.

### 6.3 Barriers
For each resource, walk its uses in execution order and compute `access_state` transitions (`synchronization`, `access`, `layout`) from the declared usages:

| Usage | synchronization | access | layout |
|---|---|---|---|
| `render_target` | render_target | render_target | render_target |
| `depth_write` | depth_stencil | depth_write | depth_write |
| `depth_read` | depth_stencil \| pixel/compute shading | depth_read (+ shader_resource) | depth_read |
| `srv_pixel` | pixel_shading | shader_resource | shader_resource |
| `srv_compute` | compute_shading | shader_resource | shader_resource |
| `srv_graphics` (buffers) | vertex_shading \| pixel_shading | shader_resource | — |
| `index_and_srv_graphics` (buffers) | index_input \| vertex_shading \| pixel_shading | index_buffer \| shader_resource | — |
| `uav` | compute_shading (or pixel) | unordered_access | unordered_access |
| `copy_source` / `copy_destination` | copy | copy_source / copy_destination | copy_source / copy_destination (`common` on the copy queue) |
| `indirect_arguments` | execute_indirect | indirect_argument | — |

- Barriers are emitted **at the start of the consuming pass**, batched into one `barrier()` call per pass.
- Consecutive reads with compatible layouts merge (no barrier between two `srv` reads).
- UAV→UAV on the same resource in consecutive passes emits an access-only barrier.
- Cross-queue resources: when a resource is produced on one queue and consumed on another, the transition is placed on the **producer** queue, at the end of its batch before the signal, into a layout valid on both (`common` / `shader_resource` / `unordered_access`). The fence then makes it visible to the consumer, whose first access starts from that layout. A texture last only read on another queue, in a layout the consumer's queue knows, is transitioned on the consumer's queue after its wait.
- Barriers live in the compiled output on virtual resources; the executor fills in the physical handles from the resource bag before recording.
- Imported resources start from their declared `initial` state and are transitioned to `final` after their last use.
- Subresource ranges are tracked per mip and layer for resources accessed with partial ranges (depth mip chain generation).
- **Acceleration structures** (task 17.5, [19 §3](19-rhi-ray-tracing.md#3-acceleration-structures)) are a third, imported-only kind. `render_graph::import_acceleration_structure` takes the `ray_tracing` view. On a pass, `render_pass_builder::build` writes a structure (`acceleration_structure_build`), and `read` reads it with ray queries in a compute pass (`acceleration_structure_compute_read`) or as a top-level build's input (`acceleration_structure_build_input`).
  - **Tracking:** like buffers, and reads merge.
  - **Recording:** the executor records their transitions as global barriers.
  - **Lookup:** `resource_bag::srv` gives the SRV the RHI made at `create`.

### 6.4 Aliasing and transient memory
1. **Lifetime:** for every transient resource, `[first_use, last_use]` in global execution order (pass index). For resources touched by async compute batches, the interval is widened to the span between the fences that bound those batches, because concurrently executing queues can't share memory safely.
2. **Placement:** resources are sorted by size (descending, ties by index) and placed into **one transient heap** with a greedy interval-graph allocation. A resource takes the lowest aligned offset whose occupants' lifetimes don't overlap its own. Sizes and alignment come from `rhi::memory::requirements` through a callback, which the graph binds to the pool's cached requirements and tests replace with fixed sizes, so the compiler itself stays pure. Alignment is 64 KiB (4 MiB for MSAA, which is unused).
3. **Heaps:** the `transient_resource_pool` takes the `rhi::memory` and `rhi::resources` views (D-95, D-96): it creates heaps and placed resources through `memory` (`requirements`, `create_heap`, `create_placed_texture`, `create_placed_buffer`, `destroy(heap_handle)`) and destroys evicted placed resources through `resources::destroy`. It owns one `heap_kind::all_resources` heap per frame in flight (resource heap tier 2 is required by the capability gate, [09 §8.5](09-rhi.md#85-placed-resources-and-heaps-rhimemoryh)). It grows in 64 MiB steps on demand and, after 120 frames below its size, shrinks to the most those frames needed, rounded up to 64 MiB.
4. **Physical resource cache:** placed resources are cached by `(description hash, heap, offset)` across frames, so a steady-state frame creates no D3D12 resources. Bindless SRV/UAV indices for transient resources are created fresh each frame in the frame context's **descriptor range**, with `frame_scheduler::create_frame_srv/uav` ([17 §4](17-graphics-frames-and-transfers.md#4-graphicsframe_schedulerh), D-88).
5. **Aliasing barriers:** the first use of a transient texture gets `layout undefined → target` with `discard` (§6.3), followed by a clear or a full overwrite; when its memory is shared with an earlier resource, the barrier also waits for all earlier work on the queue. A pass that writes only part of a fresh aliased texture fails a debug check at compile time unless it declares the write with `write_flags::needs_clear`. (The executor doesn't clear such textures yet; the renderer's first user adds the clear.)
6. Aliasing can be switched off (`render_graph_configuration::aliasing`, from `render.graph_aliasing: false`) for debugging, and is always off for the resource the debug blit pass reads with `read_for_debug`.

### 6.5 Compiled output
The compiler (private, `lib/avis/graphics/render_graph_compiler.h`) runs one function per phase on the build tables: `cull`, `assign_queues`, `build_batches`, `compute_lifetimes`, `place_resources`, `place_barriers`. Placement comes before barriers, so the first use of shared memory knows to wait (§6.4 step 5).

```cpp
struct compiled_graph
{
    // all spans point into the render graph's linear_arena
    std::span<std::uint8_t> culled;                     // per pass
    std::span<std::uint32_t> order;                     // the passes that run, in declaration order
    std::span<rhi::queue_type> queues;                  // per pass
    std::span<std::uint32_t> pass_batches;              // per pass
    std::span<submission_batch> batches;                // with waits, ready_after points, signal, end barriers
    std::span<std::array<std::uint32_t, 3>> coverage;   // per batch: the latest batch of each queue it waits for
    std::span<compiled_resource> resources;             // lifetime, RHI description, size, heap offset
    std::span<barrier_batch> pass_barriers;             // per pass, recorded before it
    std::array<end_of_frame_list, 3> end_of_frame;      // per queue: imports' final transitions
    memory_statistics statistics;                       // heap size, aliased vs non-aliased bytes
};
```

## 7. Execution phase
1. **Materialise:** for each transient resource, look up or create the placed resource in the pool, then create its bindless views (SRV, UAV per mip) in the frame's descriptor range with `create_frame_srv/uav`, and its RTV/DSV views. Imported resources map directly. The results fill the **`resource_bag`** (§3.4).
2. **Record in parallel:** the ordered pass list (per queue) is split into **recording groups** of about `group_target_milliseconds` (1 ms) of estimated GPU work, never across batches. Estimates come from the GPU profiler's timings of frame *N − F* (`completed_gpu_timings`, [17 §6](17-graphics-frames-and-transfers.md#6-graphicsgpu_profilerh)), matched by pass name; without a profiler or timings, a group is `passes_per_group_without_timings` (4) passes. The frame chain calls `gpu_profiler::prepare_frame` for the token before `execute`. Groups are recorded in parallel with `stdexec::bulk` on the parallel scheduler ([15 §4.1](15-parallel-scheduler.md#41-scheduler)). `execute` returns a sender: the bulk is composed into the frame chain with `let_value`, so nothing waits on it ([17 §4](17-graphics-frames-and-transfers.md#4-graphicsframe_schedulerh)). Each group acquires its own command list of the matching queue type (`rhi::command_lists::acquire<Queue>`, the RHI's command-list view, [09 §4.3](09-rhi.md#43-subsystem-views), [09 §7](09-rhi.md#7-command-lists-and-recorders-rhicommand_listh)) and keeps it until submit. Every pass in the group records through a recorder of its own type cut from that list: the list's own recorder for a pass of the list's type, `narrow()` for a compute or copy pass on the graphics queue (D-92). The acquire returns a `result` ([D-86](09-rhi.md#d-86-result-from-acquire_command_list)); a failure (out of memory, device lost) makes `execute` complete with `set_error`, and the lists already acquired for the frame are discarded when the graph destroys them. For each pass, the group:
   - emits the pass's barrier batch,
   - `begin_event(pass name)` and, with a profiler, `begin_timing`,
   - calls the execute lambda with its pass data, the `resource_bag` and the pass context of the type fixed by its add function,
   - `end_timing` and `end_event`.

   **Frame memory exhaustion** (17 Q3, D-98): when materialise or a pass's `allocate_constants` finds the frame's allocator or descriptor range full, `execute` completes with `set_error(transient_memory_exhausted)` once the groups have finished, and submits nothing. The lists already acquired are discarded when the graph destroys them, and the frame chain skips the frame ([17 §4](17-graphics-frames-and-transfers.md#4-graphicsframe_schedulerh)). `allocate_constants` returns a plain address, so it reports the failure by throwing `avis::runtime_error`, which the group catches.
3. **Submit:** after all groups finish, the command lists are submitted **in order** per queue, with the waits and signals from the compiled batches. Imported resources with a `ready_after` point add a wait on it to the first batch that uses them; points already complete are skipped (09 §23.2). The graph records no upload copies itself: the upload queue's own flush does, before the graph executes (17 Q5, D-103).
4. **End of frame:** final-state transitions for imported resources are recorded in a trailing list per queue that used them. `execute` completes with a `submitted_frame` holding the last submission of every queue the graph used (graphics, async compute, copy), which is handed to `end_frame`. All of them are needed: async compute work whose result no later graphics batch waits on (a histogram read next frame, for example) still reads the frame's upload memory and descriptors, so the frame context may only be recycled once it's complete too.

Determinism of recording: command list contents don't depend on which worker recorded them, and submission order is fixed.

## 8. Multi-view
- A **view** is a camera plus an output target and size: the main viewport, picture-in-picture views (for example, a top-down view), or future sensor views.
- The renderer builds each view's pass chain inside `begin_view(name)`. Resource and pass names are qualified (`main/gbuffer.albedo`, `topdown/lighting.hdr`), so the debug UI can tell them apart.
- **Shared work across views** is declared once, outside any view scope: the frame-data copies (pass 0, `upload_frame_data`), and the scene buffers (instances, materials, the global light list). Residency uploads aren't graph work: the upload queue's flush carries them (§7, D-103). Per-view passes read them. Work that depends on the view frustum is per view: CSM cascades, light clusters, and point-cloud LOD selection.
- Per-view **persistent resources** (TAA history, previous depth, exposure) are kept in a `view_history` store owned by the renderer, keyed by view name. They're imported every frame with ping-pong indices, and released when a view hasn't been used for 60 frames.
- Views are independent, so their recording groups parallelise naturally.

### 8.1 View scope API

```cpp
namespace avis::graphics
{
    // RAII: while alive, pass and resource names created through the graph get the "<view name>/" prefix
    class view_scope
    {
    public:
        view_scope(view_scope&&) noexcept;
        view_scope& operator=(view_scope&&) = delete;
        view_scope(const view_scope&) = delete;
        ~view_scope();                                   // ends the scope

        std::string_view name() const noexcept;
    };

    view_scope render_graph::begin_view(std::string_view view_name);
    // view_relative textures created in the scope resolve against view_size
    view_scope render_graph::begin_view(std::string_view view_name, texture_extent view_size);
}
```

The scope **only affects naming**, plus everything keyed by name:
- qualified pass and resource names (`main/gbuffer.albedo`) in `graph_debug_information`, the debug UI and the debug blit selection (§9);
- the key for per-view persistent resources in `view_history`.

Dependencies still come only from the handles passed between passes, so a scope never changes culling, ordering, barriers or aliasing.

### 8.2 Rules
1. **No nesting.** Calling `begin_view` while a scope is alive is a programming error (asserted in debug builds).
2. **Ended before compile.** Every `view_scope` must be destroyed before `render_graph::compile()`. `compile()` asserts that no scope is open.
3. **Unique per frame.** A view name may be used for one scope per frame. A second `begin_view` with the same name in the same frame is asserted.
4. **Valid names.** View names are non-empty and contain no `/`, which is the qualification separator.
5. **Free cross-scope reads.** Resources created in another view's scope or in the shared section (outside any scope) can be read freely through their handles. Scopes don't restrict access.
6. **Shared work goes outside scopes.** Work that doesn't depend on the view frustum (frame-data copies, scene buffers) is declared once, outside any scope, and keeps its unqualified name.
7. **Imports inside a scope are qualified too.** `import_texture("output", …)` inside `main` is named `main/output`, so per-view imports (output target, history) are distinct in the debug UI.

### 8.3 Example

```cpp
void scene_renderer::build_frame(graphics::render_graph& graph, std::span<const view_setup> views)
{
    graph.reset();

    // shared work, outside any scope: names stay unqualified ("upload_frame_data", "instances")
    const scene_buffers& scene = add_upload_frame_data(graph, snapshot_);

    for (const view_setup& view : views)                           // e.g. { "main", … }, { "topdown", … }
    {
        graphics::view_scope scope = graph.begin_view(view.name);   // names now get the "main/" prefix

        // per-view persistent resources, looked up by view name
        view_history& history = history_store_.acquire(view.name);
        graphics::texture taa_history = graph.import_texture("taa_history", history.taa_read(),
                                                             rhi::access_states::shader_resource,
                                                             rhi::access_states::shader_resource);
        graphics::texture output = graph.import_texture("output", view.output_texture,
                                                        rhi::access_states::common,
                                                        rhi::access_states::common);

        // the same pass-building functions for every view; they just call add_*_pass
        const depth_data& depth = add_depth_prepass(graph, scene, view.camera);        // "main/depth_prepass"
        const gbuffer_data& gbuffer = add_gbuffer_pass(graph, scene, depth, view);    // "main/gbuffer", "main/gbuffer.albedo"
        const lighting_data& lighting = add_lighting_pass(graph, scene, gbuffer, view);
        const taa_data& taa = add_taa_pass(graph, lighting, taa_history, view);
        add_tonemap_and_present(graph, taa, output);                                  // writes an import: never culled
    }   // scope ends here: the next view gets its own prefix

    graph.compile();                                                // rule 2: no scope is open any more
}
```

## 9. Debug introspection
`graph_debug_information` (`graph_debug_information.h`) exposes, after compile and until the next `reset()`:
- every pass (name, type, queue, culled flag, GPU time of frame *N − F* from the profiler's `completed_gpu_timings`, when the graph has a profiler, [17 §6](17-graphics-frames-and-transfers.md#6-graphicsgpu_profilerh); filled in by `execute`)
- every resource (qualified name, resolved description, imported and debug-selected flags, producer and consumer passes, heap offset and whether it's aliased, lifetime interval)
- the transient heap size, aliased and non-aliased bytes, and the number of recording groups of the last execute

The Workbench shows this as a list ([12 §6](12-workbench.md#6-panels-and-controls)), and the user picks a resource (and mip/slice) for the **debug blit pass** ([11 §11](11-renderer.md#11-debug-blit-pass)). The selection is given to the graph builder in the next frame. The debug pass then reads the selected resource with `render_pass_builder::read_for_debug`, which keeps it and its producers alive like any read and excludes it from aliasing.



## 10. Testing
- **The compiler's output, without a GPU.** The RHI's recorders are concrete classes, so there is no "null RHI recorder". Since the compiler is pure (sizes come from the requirements callback, §6.4), tests check `compiled_graph` directly instead: culling cases, versioning assertions, queue assignment, batches, waits and signals, barrier sequences (including per-mip and cross-queue handoffs), and placements. The placement function runs on hand-built lifetimes and fixed sizes: no overlapping lifetimes share memory over 1,000 random graphs, and a fixed set gives a golden placement. Graphs are built on the RHI test fixture only because the constructor takes RHI views; nothing is recorded.
- `linear_arena`: alignment, large allocations, destructor order on `reset()`, block retention limit, `arena_allocator` with `std::vector`.
- `resource_bag`: undeclared-access assertion in debug builds.
- Compile-time tests (`static_assert` on `requires`): a compute pass's execute lambda can't take a `graphics_pass_context`, and a compute context doesn't expose `draw`.
- The executor on the GPU (WARP or hardware): parallel recording in groups, narrowed recorders, `ready_after` waits, `submitted_frame` covering every queue, and failures and stops that submit nothing.
- GPU frame tests with the debug layer and GPU-based validation: the minimal frame of §3.6 (readback of the clear color and the triangle), async compute, two transient render targets sharing memory, two views, and a chain of 100 frames that reaches a steady state with no new placed resources, heaps or command allocators.

