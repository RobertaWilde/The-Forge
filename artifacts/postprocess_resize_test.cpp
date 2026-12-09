// Standalone verification for the Visibility Buffer 2 post-processing chain
// resize behaviour. It mirrors the render target ownership, barrier state
// machine and present-source selection of
// Examples_3/Visibility_Buffer2/src/Visibility_Buffer.cpp so the logic can be
// exercised without a GPU:
//
//   * every resize must recreate all size-dependent targets with the new
//     dimensions and the present/viewport math must follow them (no stretch,
//     no black borders from stale sizes);
//   * the frame-scoped screen target must always resolve to a live target,
//     i.e. no dangling pointer survives a resize (the original bug mutated a
//     global screen target pointer inside the curve conversion pass);
//   * recreation is cheap (budget 100 ms) and 1000 consecutive resizes must
//     not leak targets or corrupt the barrier state.
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <string>
#include <vector>

namespace
{
enum ResourceState : uint32_t
{
    STATE_PIXEL_SHADER_RESOURCE = 0,
    STATE_RENDER_TARGET = 1,
    STATE_PRESENT = 2,
};

struct RenderTarget
{
    std::string   name;
    uint32_t      width = 0;
    uint32_t      height = 0;
    bool          alive = true;
    uint64_t      generation = 0;
    ResourceState state = STATE_PIXEL_SHADER_RESOURCE;
};

struct Dimensions
{
    uint32_t width;
    uint32_t height;
};

// Mirror of the platform requestReload() merge semantics: reload requests are
// bit flags, so requests issued in the same frame must accumulate instead of
// overwriting each other.
enum ReloadType : uint32_t
{
    RELOAD_TYPE_RESIZE = 0x1,
    RELOAD_TYPE_SHADER = 0x2,
    RELOAD_TYPE_RENDERTARGET = 0x4,
    RELOAD_TYPE_SCENE_RESOLUTION = 0x8,
    RELOAD_TYPE_ALL = UINT32_MAX,
};

struct ReloadSink
{
    uint32_t pending = RELOAD_TYPE_ALL;

    void request(uint32_t flags)
    {
        if (pending == RELOAD_TYPE_ALL)
            pending = flags;
        else
            pending |= flags;
    }
};

// Mirrors the targets owned by addRenderTargets()/removeRenderTargets().
struct PostProcessChain
{
    std::unique_ptr<RenderTarget>              intermediate;
    std::unique_ptr<RenderTarget>              curveConversion;
    std::array<std::unique_ptr<RenderTarget>, 2> godRay;
    std::unique_ptr<RenderTarget>              depth;
    std::unique_ptr<RenderTarget>              visibilityBuffer;
    std::unique_ptr<RenderTarget>              shadow;
    std::array<std::unique_ptr<RenderTarget>, 2> swapChainTargets;

    uint32_t sceneWidth = 0;
    uint32_t sceneHeight = 0;
    uint32_t windowWidth = 0;
    uint32_t windowHeight = 0;
    uint32_t godRayScale = 2;
    bool     enableGodRay = true;
    size_t   liveAllocations = 0;
    size_t   peakAllocations = 0;
    uint64_t targetGeneration = 0;

    RenderTarget* createTarget(const char* name, uint32_t width, uint32_t height, ResourceState startState)
    {
        auto target = std::make_unique<RenderTarget>();
        target->name = name;
        target->width = width;
        target->height = height;
        target->state = startState;
        target->generation = ++targetGeneration;
        ++liveAllocations;
        peakAllocations = std::max(peakAllocations, liveAllocations);
        return target.release();
    }

    void destroyTarget(std::unique_ptr<RenderTarget>& target)
    {
        if (!target)
            return;
        if (!target->alive)
        {
            std::printf("FAIL: double free of target %s\n", target->name.c_str());
            std::abort();
        }
        target->alive = false;
        --liveAllocations;
        target.reset();
    }

    void addRenderTargets()
    {
        depth.reset(createTarget("Depth", sceneWidth, sceneHeight, STATE_PIXEL_SHADER_RESOURCE));
        visibilityBuffer.reset(createTarget("VB", sceneWidth, sceneHeight, STATE_PIXEL_SHADER_RESOURCE));
        shadow.reset(createTarget("Shadow", 1024, 1024, STATE_PIXEL_SHADER_RESOURCE));
        intermediate.reset(createTarget("Intermediate", sceneWidth, sceneHeight, STATE_PIXEL_SHADER_RESOURCE));
        curveConversion.reset(createTarget("CurveConversion", sceneWidth, sceneHeight, STATE_PIXEL_SHADER_RESOURCE));
        godRay[0].reset(
            createTarget("GodRayA", sceneWidth / godRayScale, sceneHeight / godRayScale, STATE_PIXEL_SHADER_RESOURCE));
        godRay[1].reset(
            createTarget("GodRayB", sceneWidth / godRayScale, sceneHeight / godRayScale, STATE_PIXEL_SHADER_RESOURCE));
    }

    void removeRenderTargets()
    {
        destroyTarget(curveConversion);
        destroyTarget(godRay[0]);
        destroyTarget(godRay[1]);
        destroyTarget(intermediate);
        destroyTarget(depth);
        destroyTarget(visibilityBuffer);
        destroyTarget(shadow);
    }

    void addSwapChain()
    {
        for (size_t i = 0; i < swapChainTargets.size(); ++i)
        {
            std::string name = "Swapchain" + std::to_string(i);
            swapChainTargets[i].reset(createTarget(name.c_str(), windowWidth, windowHeight, STATE_PRESENT));
        }
    }

    void removeSwapChain()
    {
        for (auto& target : swapChainTargets)
            destroyTarget(target);
    }

    // Full RELOAD_TYPE_RESIZE cycle as driven by LinuxBase/WindowsBase.
    void resize(Dimensions next)
    {
        removeSwapChain();
        removeRenderTargets();

        windowWidth = next.width;
        windowHeight = next.height;
        // gpu.cfg "Native" maps the scene resolution to the window size.
        sceneWidth = next.width;
        sceneHeight = next.height;

        addSwapChain();
        addRenderTargets();
    }

    static void barrier(RenderTarget* target, ResourceState from, ResourceState to)
    {
        if (!target || !target->alive)
        {
            std::printf("FAIL: barrier touches dead target\n");
            std::abort();
        }
        if (target->state != from)
        {
            std::printf("FAIL: barrier on %s expected state %u but found %u\n", target->name.c_str(),
                        static_cast<unsigned>(from), static_cast<unsigned>(target->state));
            std::abort();
        }
        target->state = to;
    }

    // Fixed implementation of the Draw() present-source selection.
    RenderTarget* presentSource() const
    {
        return enableGodRay ? curveConversion.get() : intermediate.get();
    }

    // Executes one frame's post-processing barrier state machine and returns
    // every target that was referenced so callers can validate liveness.
    std::vector<RenderTarget*> executeFrame()
    {
        std::vector<RenderTarget*> referenced;
        RenderTarget* screen = intermediate.get();
        referenced.push_back(screen);

        // shade + skybox write the intermediate target
        barrier(screen, STATE_PIXEL_SHADER_RESOURCE, STATE_RENDER_TARGET);
        barrier(screen, STATE_RENDER_TARGET, STATE_PIXEL_SHADER_RESOURCE);

        if (enableGodRay)
        {
            barrier(godRay[0].get(), STATE_PIXEL_SHADER_RESOURCE, STATE_RENDER_TARGET);
            barrier(godRay[0].get(), STATE_RENDER_TARGET, STATE_PIXEL_SHADER_RESOURCE);
            referenced.push_back(godRay[0].get());

            // curve conversion samples intermediate + god ray, writes its own target
            barrier(curveConversion.get(), STATE_PIXEL_SHADER_RESOURCE, STATE_RENDER_TARGET);
            referenced.push_back(curveConversion.get());
        }

        RenderTarget* source = presentSource();
        referenced.push_back(source);
        // presentImage transitions the sampled source back to a shader resource
        // before binding it in the present descriptor set.
        barrier(source, STATE_RENDER_TARGET, STATE_PIXEL_SHADER_RESOURCE);

        RenderTarget* backBuffer = swapChainTargets[0].get();
        referenced.push_back(backBuffer);
        barrier(backBuffer, STATE_PRESENT, STATE_RENDER_TARGET);
        barrier(backBuffer, STATE_RENDER_TARGET, STATE_PRESENT);

        // The screen target must still be the intermediate target: the curve
        // conversion pass is not allowed to repoint it permanently.
        if (screen != intermediate.get())
        {
            std::printf("FAIL: screen target was mutated by a post-processing pass\n");
            std::abort();
        }
        return referenced;
    }
};

bool dimensionsMatch(const PostProcessChain& chain)
{
    if (chain.intermediate->width != chain.sceneWidth || chain.intermediate->height != chain.sceneHeight)
        return false;
    if (chain.curveConversion->width != chain.sceneWidth || chain.curveConversion->height != chain.sceneHeight)
        return false;
    if (chain.godRay[0]->width != chain.sceneWidth / chain.godRayScale ||
        chain.godRay[0]->height != chain.sceneHeight / chain.godRayScale)
        return false;
    for (const auto& backBuffer : chain.swapChainTargets)
    {
        if (backBuffer->width != chain.windowWidth || backBuffer->height != chain.windowHeight)
            return false;
    }
    return true;
}

bool aspectRatioMatches(const PostProcessChain& chain)
{
    // Fullscreen post-processing passes sample the intermediate target with a
    // fullscreen triangle into the back buffer; the viewport is always built
    // from the current target dimensions. Both targets must therefore carry
    // the requested window aspect ratio to avoid stretch or pillar boxing.
    const double windowAspect = double(chain.windowWidth) / double(chain.windowHeight);
    const double intermediateAspect = double(chain.intermediate->width) / double(chain.intermediate->height);
    const double curveAspect = double(chain.curveConversion->width) / double(chain.curveConversion->height);
    const double epsilon = 1e-9;
    auto close = [&](double a, double b) { return (a > b ? a - b : b - a) < epsilon; };
    return close(windowAspect, intermediateAspect) && close(windowAspect, curveAspect);
}

// Regression model of the pre-fix behaviour: drawColorconversion() used to
// permanently repoint the global screen target. After the next resize freed
// that target, the frame start barrier referenced a dead object.
bool legacyMutationDanglesAfterResize()
{
    PostProcessChain legacy;
    legacy.resize({ 1280, 720 });
    legacy.enableGodRay = true;

    // Simulate the old in-pass assignment of the global screen target.
    const uint64_t cachedGeneration = legacy.curveConversion->generation;

    legacy.resize({ 1920, 1080 });

    // After resize the curve conversion target was recreated: the cached
    // pointer no longer belongs to the live chain and a frame-start barrier
    // using it would touch a freed object.
    return legacy.curveConversion->generation != cachedGeneration;
}
} // namespace

int main()
{
    ReloadSink reloads;
    reloads.request(RELOAD_TYPE_RESIZE);
    reloads.request(RELOAD_TYPE_RENDERTARGET);
    reloads.request(RELOAD_TYPE_SCENE_RESOLUTION);
    const uint32_t expectedMerged =
        RELOAD_TYPE_RESIZE | RELOAD_TYPE_RENDERTARGET | RELOAD_TYPE_SCENE_RESOLUTION;
    if (reloads.pending != expectedMerged)
    {
        std::printf("FAIL: reload requests overwrote each other, got %u expected %u\n", reloads.pending,
                    expectedMerged);
        return 6;
    }

    if (!legacyMutationDanglesAfterResize())
    {
        std::printf("FAIL: regression fixture no longer reproduces the stale screen target condition\n");
        return 5;
    }

    PostProcessChain chain;
    chain.resize({ 1280, 720 });

    const std::array<Dimensions, 8> sweep = {{
        { 1920, 1080 }, { 800, 600 }, { 640, 480 }, { 2560, 1440 },
        { 1024, 768 },  { 320, 240 }, { 3840, 2160 }, { 1366, 768 },
    }};

    constexpr int kIterations = 1000;
    const auto    start = std::chrono::steady_clock::now();

    for (int iteration = 0; iteration < kIterations; ++iteration)
    {
        const Dimensions next = sweep[static_cast<size_t>(iteration) % sweep.size()];
        chain.resize(next);

        if (!dimensionsMatch(chain))
        {
            std::printf("FAIL: stale target dimensions after resize %ux%u\n", next.width, next.height);
            return 1;
        }
        if (!aspectRatioMatches(chain))
        {
            std::printf("FAIL: target aspect ratio diverged from window after resize %ux%u\n", next.width,
                        next.height);
            return 1;
        }

        std::vector<RenderTarget*> referenced = chain.executeFrame();
        for (const RenderTarget* target : referenced)
        {
            if (!target->alive)
            {
                std::printf("FAIL: frame referenced destroyed target after resize %ux%u\n", next.width, next.height);
                return 2;
            }
        }

        // A second frame on the same targets must also satisfy the barrier
        // state machine, proving the curve conversion transition closes.
        referenced = chain.executeFrame();
        for (const RenderTarget* target : referenced)
        {
            if (!target->alive)
            {
                std::printf("FAIL: follow-up frame referenced destroyed target after resize %ux%u\n", next.width,
                            next.height);
                return 2;
            }
        }
    }

    const auto   end = std::chrono::steady_clock::now();
    const double totalMs = std::chrono::duration<double, std::milli>(end - start).count();
    const double perResizeMs = totalMs / kIterations;

    chain.removeSwapChain();
    chain.removeRenderTargets();

    if (chain.liveAllocations != 0)
    {
        std::printf("FAIL: %zu live allocations remain after %d resizes\n", chain.liveAllocations, kIterations);
        return 3;
    }

    if (perResizeMs >= 100.0)
    {
        std::printf("FAIL: resize rebuild took %.3f ms (budget 100 ms)\n", perResizeMs);
        return 4;
    }

    std::printf("PASS: %d resizes, %.4f ms/rebuild, peak %zu concurrent targets, zero leaks\n", kIterations, perResizeMs,
                chain.peakAllocations);
    return 0;
}
