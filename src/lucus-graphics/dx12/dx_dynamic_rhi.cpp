#include "dx_dynamic_rhi.hpp"

#include "validation_sink.hpp"

#include "window_manager.hpp"

#include "command_buffer.hpp"
#include "material.hpp"
#include "mesh.hpp"
#include "render_types.hpp"

#include "dx_utils.hpp"
#include "image_capture.hpp"

namespace lucus
{
    std::shared_ptr<dynamic_rhi> create_dynamic_rhi()
    {
        return std::make_shared<dx_dynamic_rhi>();
    }
}

using namespace lucus;

struct dx_dynamic_rhi::frame_readback
{
    Com<ID3D12Resource> buffer;
    D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
    UINT64 size{0};
    bool bgra{false};
};

namespace
{
    /// CPU heap after the bindless prefix: classic texture SRVs, then color/depth SRV runs.
    constexpr u32 dx_dynamic_srv_descriptor_budget()
    {
        return g_maxTexturesCount * 2u
            + g_desiredSwapchainImageCount * (g_maxMrtColorTargets + 1u);
    }

    constexpr u32 dx_dynamic_sampler_descriptor_budget()
    {
        return g_maxSamplersCount * 2u + g_maxMrtColorTargets + g_framesInFlight;
    }
}

dx_dynamic_rhi::dx_dynamic_rhi()
{
}

dx_dynamic_rhi::~dx_dynamic_rhi()
{
    fence.Reset();
    if (fenceEvent) {
        CloseHandle((HANDLE)fenceEvent);
        fenceEvent = nullptr;
    }

    commandBuffer.Reset();
    commandPool.cleanup();

    for (auto& buffer : _uniformBuffers) {
        buffer.cleanup();
    }
    _uniformBuffers.clear();

    _pipelineStates.clear();
    _textures.clear();
    _samplers.clear();

    srvHeapDesc.cleanup();
    samplerHeapDesc.cleanup();

    for (auto& context : _contexts) {
        context.cleanup();
    }
    _contexts.clear();

    drainValidationMessages();
    _infoQueue.Reset();

    _commandQueue.Reset();
    _deviceHandle.Reset();
    _device.reset();
    _DXGIFactory.Reset();
}

void dx_dynamic_rhi::init(const rhi_init_desc& desc)
{
    beginValidationSetup(desc);

    createInstance();
    createDevice();
    createSyncObjects();
    createCommandBufferPool();
    createDescriptorHeaps();

    finishValidationSetup();
}

window_context_handle dx_dynamic_rhi::createWindowContext(const window_handle& handle) 
{
    window* window = window_manager::instance().getWindow(handle);
	if (!window) {
		throw std::runtime_error("Invalid window handle provided to dx_swapchain::init");
	}

    auto& context = _contexts.emplace_back();
    context.init(_DXGIFactory, _deviceHandle, _commandQueue, mColorFormat, window);

    window_context_handle out_handle(static_cast<uint32_t>(_contexts.size()));
    _contextHandles.push_back(out_handle);

    context.color_handle = createRenderTarget(context.width, context.height, render_target_type::COLOR, context.imageCount, true);
    context.init_images(_renderTargets[context.color_handle.as_index()]);

    context.depth_handle = createRenderTarget(context.width, context.height, render_target_type::DEPTH, context.imageCount);

    return out_handle;
}

bool dx_dynamic_rhi::prepareWindowContext(const window_context_handle& ctx_handle)
{
    if (!ctx_handle.is_valid() || ctx_handle.as_index() >= _contexts.size())
    {
        return false;
    }

    auto& ctx = _contexts[ctx_handle.as_index()];
    if (ctx.currentWindowWidth() == 0 || ctx.currentWindowHeight() == 0)
    {
        return false;
    }

    if (ctx.needsResize())
    {
        resizeWindowContext(ctx);
    }
    return true;
}

void dx_dynamic_rhi::resizeWindowContext(dx_window_context& ctx)
{
    waitIdle();

    ctx.resizeSwapchain(_renderTargets[ctx.color_handle.as_index()]);
    _renderTargets[ctx.depth_handle.as_index()].resize(_deviceHandle, ctx.width, ctx.height);

    if (ctx.gbuffer.valid())
    {
        for (const auto& rt : { ctx.gbuffer.a, ctx.gbuffer.b, ctx.gbuffer.c, ctx.gbuffer.depth })
        {
            _renderTargets[rt.as_index()].resize(_deviceHandle, ctx.width, ctx.height);
        }
    }
}

void dx_dynamic_rhi::getWindowContextSize(const window_context_handle& ctx_handle, u32& width, u32& height) const
{
    width = 0, height = 0;
    if (!ctx_handle.is_valid())
    {
        return;
    }

    const auto& ctx = _contexts[ctx_handle.as_index()];
    width = ctx.width;
    height = ctx.height;
}

render_target_handle lucus::dx_dynamic_rhi::getWindowContextRenderTarget(const window_context_handle& handle, render_target_type rt_type) const
{
    if (!handle.is_valid())
        return render_target_handle();
    const auto& ctx = _contexts[handle.as_index()];
    return (rt_type == render_target_type::DEPTH) ? ctx.depth_handle : ctx.color_handle;
}

const window_gbuffer_targets& dx_dynamic_rhi::getWindowContextGBufferTargets(const window_context_handle& ctx_handle) const
{
    static const window_gbuffer_targets kEmpty{};
    if (!ctx_handle.is_valid())
    {
        return kEmpty;
    }
    return _contexts[ctx_handle.as_index()].gbuffer;
}

void dx_dynamic_rhi::ensureDeferredGBufferTargets(const window_context_handle& ctx_handle)
{
    if (!ctx_handle.is_valid())
    {
        return;
    }
    dx_window_context& ctx = _contexts[ctx_handle.as_index()];
    if (ctx.gbuffer.a.is_valid())
    {
        return;
    }

    const u32 gw = ctx.width;
    const u32 gh = ctx.height;
    if (gw == 0 || gh == 0)
    {
        return;
    }

    ctx.gbuffer.a = createRenderTarget(gw, gh, render_target_type::COLOR, g_framesInFlight);
    ctx.gbuffer.b = createRenderTarget(gw, gh, render_target_type::COLOR, g_framesInFlight);
    ctx.gbuffer.c = createRenderTarget(gw, gh, render_target_type::COLOR, g_framesInFlight);
    ctx.gbuffer.depth = createRenderTarget(gw, gh, render_target_type::DEPTH, g_framesInFlight);
}

void dx_dynamic_rhi::execute(const window_context_handle& ctx_handle, u32 frameIndex, const gpu_command_buffer& cmd, image_capture* capture)
{
    if (!ctx_handle.is_valid() || ctx_handle.as_index() >= _contexts.size())
    {
        if (capture)
        {
            throw std::runtime_error("DX12 screenshot: invalid window context");
        }
        return;
    }

    auto& ctx = _contexts[ctx_handle.as_index()];

    beginFrame(frameIndex);
    recordCommands(ctx, frameIndex, cmd);

    frame_readback readback;
    if (capture)
    {
        prepareFrameCapture(ctx, *capture, readback);
        recordFrameCapture(ctx, readback);
    }

    submitFrame();
    if (capture)
    {
        completeFrameCapture(readback, *capture);
    }

    ThrowIfFailed(ctx.swapChain->Present(1, 0), "Failed SwapChain Present");
    ctx.backBufferIndex = ctx.swapChain->GetCurrentBackBufferIndex();

    drainValidationMessages();
}

void dx_dynamic_rhi::beginFrame(u32 frameIndex)
{
    u32 currentFrame = frameIndex % g_framesInFlight;

    ThrowIfFailed(commandPool.commandAllocators[currentFrame]->Reset(), "Failed Reset Command Allocator");
    ThrowIfFailed(commandBuffer->Reset(commandPool.commandAllocators[currentFrame].Get(), nullptr), "Failed Reset Command Buffer");

    srvHeapDesc.reset_allocator(frameIndex);
    samplerHeapDesc.reset_allocator(frameIndex);
    
    if (!commandBuffer)
        throw std::runtime_error("Command buffer is null");
}

void dx_dynamic_rhi::recordCommands(const dx_window_context& ctx, u32 frameIndex, const gpu_command_buffer& cmd)
{
    const u32 currentFrame = frameIndex % g_framesInFlight;

    for (const gpu_command_base& command : cmd)
    {
        const u8* data = reinterpret_cast<const u8*>(&command);
        const gpu_command_base* gpu_cmd = &command;
        switch (gpu_cmd->type)
        {
            case gpu_command_type::RENDER_PASS_BEGIN:
                {
                    const auto* rb_cmd = reinterpret_cast<const gpu_render_pass_begin_command*>(data);

                    D3D12_CPU_DESCRIPTOR_HANDLE rtvs[g_maxMrtColorTargets]{};
                    for (u32 i = 0; i < rb_cmd->colorTargetCount; ++i)
                    {
                        assert(rb_cmd->colorTargets[i].is_valid());
                        auto& rt = _renderTargets[rb_cmd->colorTargets[i].as_index()];
                        const u32 idx = rt.bSwapChain ? ctx.backBufferIndex : currentFrame;
                        rtvs[i] = rt.color.getResourceHandle(idx);
                    }

                    D3D12_CPU_DESCRIPTOR_HANDLE dsvHandle{};
                    D3D12_CPU_DESCRIPTOR_HANDLE* dsv = nullptr;
                    if (rb_cmd->depthTargetCount > 0)
                    {
                        assert(rb_cmd->depthTarget.is_valid());
                        auto& rt = _renderTargets[rb_cmd->depthTarget.as_index()];
                        const u32 idx = rt.bSwapChain ? ctx.backBufferIndex : currentFrame;
                        dsvHandle = rt.depth.getResourceHandle(idx);
                        dsv = &dsvHandle;
                    }

                    commandBuffer->OMSetRenderTargets(rb_cmd->colorTargetCount,
                        rb_cmd->colorTargetCount > 0 ? rtvs : nullptr, FALSE, dsv);

                    const float clearColor[] = { 0.0f, 0.0f, 0.0f, 1.0f };
                    for (u32 i = 0; i < rb_cmd->colorTargetCount; ++i)
                        commandBuffer->ClearRenderTargetView(rtvs[i], clearColor, 0, nullptr);

                    if (dsv)
                        commandBuffer->ClearDepthStencilView(*dsv, D3D12_CLEAR_FLAG_DEPTH, 1.0f, 0, 0, nullptr);
                }
                break;
            case gpu_command_type::RENDER_PASS_END:
                {
                }
                break;
            case gpu_command_type::SET_VIEWPORT:
                {
                    const auto* vp_cmd = reinterpret_cast<const gpu_set_viewport_command*>(data);
                    D3D12_VIEWPORT viewport{};
                    viewport.TopLeftX = float(vp_cmd->x);
                    viewport.TopLeftY = float(vp_cmd->y);
                    viewport.Width = float(vp_cmd->width);
                    viewport.Height = float(vp_cmd->height);
                    viewport.MinDepth = 0.f;
                    viewport.MaxDepth = 1.f;
                    commandBuffer->RSSetViewports(1, &viewport);
                }
                break;
            case gpu_command_type::SET_SCISSOR:
                {
                    const auto* sc_cmd = reinterpret_cast<const gpu_set_scissor_command*>(data);
                    D3D12_RECT scissor{};
                    scissor.left = sc_cmd->offset_x;
                    scissor.top = sc_cmd->offset_y;
                    scissor.right = sc_cmd->extent_x;
                    scissor.bottom = sc_cmd->extent_y;
                    commandBuffer->RSSetScissorRects(1, &scissor);
                }
                break;
            case gpu_command_type::IMAGE_BARRIER:
                {
                    const auto* ib_cmd = reinterpret_cast<const gpu_image_barrier_command*>(data);
                    auto rt_handle = ib_cmd->rt_handle;
                    assert(rt_handle.is_valid());

                    auto& rt = _renderTargets[rt_handle.as_index()];
                    const u32 index = rt.bSwapChain ? ctx.backBufferIndex : currentFrame;

                    dx_images* images = nullptr;
                    if (ib_cmd->aspect == image_barrier_aspect::COLOR)
                    {
                        assert(rt.bColor);
                        images = &rt.color;
                    }
                    else if (ib_cmd->aspect == image_barrier_aspect::DEPTH)
                    {
                        assert(rt.bDepth);
                        images = &rt.depth;
                    }

                    assert(images);
                    assert(index < images->images.size());
                    assert(index < images->states.size());

                    D3D12_RESOURCE_STATES before = images->states[index];
                    if (ib_cmd->src != resource_state::UNDEFINED)
                    {
                        before = utils::to_dx12_resource_state(ib_cmd->src);
                    }

                    const D3D12_RESOURCE_STATES after = utils::to_dx12_resource_state(ib_cmd->dst);
                    if (before != after)
                    {
                        D3D12_RESOURCE_BARRIER barrier{};
                        barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
                        barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
                        barrier.Transition.pResource = images->images[index].Get();
                        barrier.Transition.StateBefore = before;
                        barrier.Transition.StateAfter = after;
                        barrier.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
                        commandBuffer->ResourceBarrier(1, &barrier);
                    }

                    images->states[index] = after;
                }
                break;
            case gpu_command_type::BIND_PIPELINE:
                {
                    const auto* bp_cmd = reinterpret_cast<const gpu_bind_pipeline_command*>(data);
                    auto found = _pipelineStates.find(bp_cmd->pso_handle.get());
                    assert(found != _pipelineStates.end());
                    auto& pso = found->second;
                    commandBuffer->SetGraphicsRootSignature(pso.getRootSignature().Get());
                    commandBuffer->SetPipelineState(pso.getPipeline().Get());
                }
                break;
            case gpu_command_type::BIND_UNIFORM_BUFFER:
                {
                    const auto* bu_cmd = reinterpret_cast<const gpu_bind_uniform_buffer_command*>(data);
                    auto& ub = _uniformBuffers[bu_cmd->ub_handle.as_index()];
                    // Root parameter index must match `shader_binding` for the first CBVs (VIEW=0 .. LIGHT=3).
                    commandBuffer->SetGraphicsRootConstantBufferView((u32)bu_cmd->position, ub.get()->GetGPUVirtualAddress() + bu_cmd->offset);
                }
                break;
            case gpu_command_type::BIND_TEXTURE:
                {
                    const auto* bt_cmd = reinterpret_cast<const gpu_bind_texture_command*>(data);
                    auto found_tex = _textures.find(bt_cmd->tex_handle.get());
                    if (found_tex == _textures.end()) {
                        throw std::runtime_error("failed to bind texture! texture " + std::to_string(bt_cmd->tex_handle.get()) + " is not on the GPU!");
                    }
                    auto& tex = found_tex->second;
                    srvHeapDesc.copy(tex.index, frameIndex);
                }
                break;
            case gpu_command_type::BIND_SAMPLER:
                {
                    const auto* bs_cmd = reinterpret_cast<const gpu_bind_sampler_command*>(data);
                    auto& smpl = _samplers[bs_cmd->smpl_handle.as_index()];
                    samplerHeapDesc.copy(smpl.index, frameIndex);
                }
                break;
            case gpu_command_type::BIND_RENDER_TARGET:
                {
                    const auto* br_cmd = reinterpret_cast<const gpu_bind_render_target_command*>(data);
                    auto rt_handle = br_cmd->rt_handle;
                    assert(rt_handle.is_valid());

                    auto& rt = _renderTargets[rt_handle.as_index()];
                    const u32 index = rt.bSwapChain ? ctx.backBufferIndex : currentFrame;

                    const dx_images* images = nullptr;
                    if (br_cmd->type == render_target_type::COLOR)
                    {
                        assert(rt.bColor);
                        images = &rt.color;
                    }
                    else if (br_cmd->type == render_target_type::DEPTH)
                    {
                        assert(rt.bDepth);
                        images = &rt.depth;
                    }

                    assert(images);
                    assert(images->bShaderRead);
                    assert(index < images->images.size());
                    srvHeapDesc.copy(images->getShaderHandle(index), frameIndex);
                }
                break;
            case gpu_command_type::BIND_DESCRIPTION_TABLE:
                {
                    const auto* bd_cmd = reinterpret_cast<const gpu_bind_description_table_command*>(data);
                    ID3D12DescriptorHeap* heaps[] = { srvHeapDesc.shaderHeap.Get(), samplerHeapDesc.shaderHeap.Get() };
                    commandBuffer->SetDescriptorHeaps(2, heaps);

                    commandBuffer->SetGraphicsRootDescriptorTable((u32)shader_binding::TEXTURE,            srvHeapDesc.getShaderHeadHandle(frameIndex, 0));
                    commandBuffer->SetGraphicsRootDescriptorTable((u32)shader_binding::SHADOW_MAP,         srvHeapDesc.getShaderHeadHandle(frameIndex, 1));
                    commandBuffer->SetGraphicsRootDescriptorTable((u32)shader_binding::SAMPLER,            samplerHeapDesc.getShaderHeadHandle(frameIndex, 0));
                    commandBuffer->SetGraphicsRootDescriptorTable((u32)shader_binding::SHADOW_MAP_SAMPLER, samplerHeapDesc.getShaderHeadHandle(frameIndex, 1));
                    commandBuffer->SetGraphicsRootDescriptorTable((u32)shader_binding::BINDLESS,         srvHeapDesc.getBindlessTableGpuStart());
                    commandBuffer->SetGraphicsRootDescriptorTable((u32)shader_binding::BINDLESS_SAMPLER, samplerHeapDesc.getBindlessTableGpuStart());
                    if (bd_cmd->pass == render_pass_name::DEFERRED_LIGHTING_PASS)
                    {
                        commandBuffer->SetGraphicsRootDescriptorTable((u32)shader_binding::GBUFFER_A,          srvHeapDesc.getShaderHeadHandle(frameIndex, 2));
                        commandBuffer->SetGraphicsRootDescriptorTable((u32)shader_binding::GBUFFER_B,          srvHeapDesc.getShaderHeadHandle(frameIndex, 3));
                        commandBuffer->SetGraphicsRootDescriptorTable((u32)shader_binding::GBUFFER_C,          srvHeapDesc.getShaderHeadHandle(frameIndex, 4));
                        commandBuffer->SetGraphicsRootDescriptorTable((u32)shader_binding::GBUFFER_DEPTH,      srvHeapDesc.getShaderHeadHandle(frameIndex, 5));
                        commandBuffer->SetGraphicsRootDescriptorTable((u32)shader_binding::GBUFFER_SAMPLER,    samplerHeapDesc.getShaderHeadHandle(frameIndex, 2));
                    }
                    srvHeapDesc.head_to_current(frameIndex);
                    samplerHeapDesc.head_to_current(frameIndex);
                }
                break;
            case gpu_command_type::SET_BINDLESS:
                {
                    (void)reinterpret_cast<const gpu_set_bindless_command*>(data);
                }
                break;
            case gpu_command_type::BIND_VERTEX_BUFFER:
                {
                    const auto* bv_cmd = reinterpret_cast<const gpu_bind_vertex_command*>(data);
                    auto found = _meshes.find(bv_cmd->msh_handle.get());
                    assert(found != _meshes.end());
                    auto& gpuMesh = found->second;
                    commandBuffer->IASetVertexBuffers(0, 1, &gpuMesh.vbView);
                }
                break;
            case gpu_command_type::DRAW_INDEXED:
                {
                    const auto* di_cmd = reinterpret_cast<const gpu_draw_indexed_command*>(data);
                    auto found = _meshes.find(di_cmd->msh_handle.get());
                    assert(found != _meshes.end());
                    auto& gpuMesh = found->second;
                    commandBuffer->IASetIndexBuffer(&gpuMesh.ibView);
                    commandBuffer->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    commandBuffer->DrawIndexedInstanced(di_cmd->indexCount, 1, 0, 0, 0);
                }
                break;
            case gpu_command_type::DRAW_VERTEX:
                {
                    const auto* dv_cmd = reinterpret_cast<const gpu_draw_vertex_command*>(data);
                    commandBuffer->IASetPrimitiveTopology(D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                    commandBuffer->DrawInstanced(dv_cmd->vertexCount, 1, 0, 0);
                }
                break;
            default:
                {
                    std::printf("execute cmd doesn't handled %d\n", (u32)gpu_cmd->type);
                }
                break;
        }
    }
}

void dx_dynamic_rhi::submitFrame()
{
    ThrowIfFailed(commandBuffer->Close(), "Failed Close Command Buffer");

    ID3D12CommandList* command_lists[] = { commandBuffer.Get() };
    _commandQueue->ExecuteCommandLists(1, command_lists);

    waitIdle();
}

void dx_dynamic_rhi::prepareFrameCapture(const dx_window_context& ctx, image_capture& capture, frame_readback& readback)
{
    auto& target = _renderTargets[ctx.color_handle.as_index()].color;
    ID3D12Resource* source = target.images[ctx.backBufferIndex].Get();
    const D3D12_RESOURCE_DESC source_desc = source->GetDesc();
    switch (source_desc.Format)
    {
        case DXGI_FORMAT_R8G8B8A8_UNORM:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            break;
        case DXGI_FORMAT_B8G8R8A8_UNORM:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            readback.bgra = true;
            break;
        default:
            throw std::runtime_error("DX12 screenshot: unsupported swapchain format " +
                std::to_string(source_desc.Format));
    }
    capture = image_capture(ctx.width, ctx.height);
    _deviceHandle->GetCopyableFootprints(&source_desc, 0, 1, 0, &readback.footprint,
        nullptr, nullptr, &readback.size);
    if (readback.size > std::numeric_limits<size_t>::max())
    {
        throw std::runtime_error("DX12 screenshot: readback buffer is too large");
    }

    const auto heap = CD3DX12_HEAP_PROPERTIES(D3D12_HEAP_TYPE_READBACK);
    const auto buffer_desc = CD3DX12_RESOURCE_DESC::Buffer(readback.size);
    ThrowIfFailed(_deviceHandle->CreateCommittedResource(&heap, D3D12_HEAP_FLAG_NONE,
        &buffer_desc, D3D12_RESOURCE_STATE_COPY_DEST, nullptr, IID_PPV_ARGS(&readback.buffer)),
        "DX12 screenshot: failed to allocate readback buffer");
}

void dx_dynamic_rhi::recordFrameCapture(const dx_window_context& ctx, const frame_readback& readback)
{
    auto& target = _renderTargets[ctx.color_handle.as_index()].color;
    ID3D12Resource* source = target.images[ctx.backBufferIndex].Get();

    D3D12_RESOURCE_BARRIER barrier = CD3DX12_RESOURCE_BARRIER::Transition(source,
        target.states[ctx.backBufferIndex], D3D12_RESOURCE_STATE_COPY_SOURCE);
    commandBuffer->ResourceBarrier(1, &barrier);

    D3D12_TEXTURE_COPY_LOCATION source_location{};
    source_location.pResource = source;
    source_location.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX;
    D3D12_TEXTURE_COPY_LOCATION destination{};
    destination.pResource = readback.buffer.Get();
    destination.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT;
    destination.PlacedFootprint = readback.footprint;
    commandBuffer->CopyTextureRegion(&destination, 0, 0, 0, &source_location, nullptr);

    barrier = CD3DX12_RESOURCE_BARRIER::Transition(source,
        D3D12_RESOURCE_STATE_COPY_SOURCE, D3D12_RESOURCE_STATE_PRESENT);
    commandBuffer->ResourceBarrier(1, &barrier);
    target.states[ctx.backBufferIndex] = D3D12_RESOURCE_STATE_PRESENT;
}

void dx_dynamic_rhi::completeFrameCapture(const frame_readback& readback, image_capture& capture)
{
    const D3D12_RANGE range{0, static_cast<SIZE_T>(readback.size)};
    void* mapped = nullptr;
    ThrowIfFailed(readback.buffer->Map(0, &range, &mapped), "DX12 screenshot: failed to map readback buffer");
    capture.copy_pixels(static_cast<const u8*>(mapped) + readback.footprint.Offset,
        static_cast<size_t>(readback.size - readback.footprint.Offset), readback.footprint.Footprint.RowPitch, readback.bgra);
    const D3D12_RANGE written{0, 0};
    readback.buffer->Unmap(0, &written);
}

void dx_dynamic_rhi::waitForFrame(u32 /*frameIndex*/)
{
}

void dx_dynamic_rhi::waitIdle()
{
    const uint64_t value = _nextFenceValue++;
    ThrowIfFailed(_commandQueue->Signal(fence.Get(), value), "Failed Queue Signal");
    const uint64_t completed = fence->GetCompletedValue();
    if (completed == std::numeric_limits<uint64_t>::max())
    {
        throw std::runtime_error("DX12 device removed while waiting for GPU");
    }
    if (completed < value)
    {
        ThrowIfFailed(fence->SetEventOnCompletion(value, (HANDLE)fenceEvent), "Failed Set Event OnCompletion");
        if (WaitForSingleObject((HANDLE)fenceEvent, INFINITE) != WAIT_OBJECT_0)
        {
            throw std::runtime_error("Failed to wait for DX12 GPU completion");
        }
        if (fence->GetCompletedValue() == std::numeric_limits<uint64_t>::max())
        {
            throw std::runtime_error("DX12 device removed while waiting for GPU");
        }
    }
}

void dx_dynamic_rhi::drainValidationMessages()
{
    if (!_infoQueue)
        return;

    validation_sink& sink = validation_sink::instance();

    const UINT64 stored = _infoQueue->GetNumStoredMessages();
    std::vector<u8> buffer;

    for (UINT64 i = 0; i < stored; ++i)
    {
        SIZE_T length = 0;
        if (FAILED(_infoQueue->GetMessage(i, nullptr, &length)) || length == 0)
            continue;

        buffer.resize(length);
        D3D12_MESSAGE* message = reinterpret_cast<D3D12_MESSAGE*>(buffer.data());
        if (FAILED(_infoQueue->GetMessage(i, message, &length)))
            continue;

        validation_severity severity = validation_severity::INFO;
        switch (message->Severity)
        {
            case D3D12_MESSAGE_SEVERITY_CORRUPTION:
            case D3D12_MESSAGE_SEVERITY_ERROR:
                severity = validation_severity::FAILURE;
                break;
            case D3D12_MESSAGE_SEVERITY_WARNING:
                severity = validation_severity::WARNING;
                break;
            case D3D12_MESSAGE_SEVERITY_INFO:
            case D3D12_MESSAGE_SEVERITY_MESSAGE:
                severity = validation_severity::INFO;
                break;
        }

        const std::string description = message->pDescription
            ? std::string(message->pDescription, message->DescriptionByteLength ? message->DescriptionByteLength - 1 : 0)
            : std::string{};

        sink.report(validation_backend::DX12, severity, std::to_string(message->ID), description);
    }

    _infoQueue->ClearStoredMessages();

    const UINT64 discarded = _infoQueue->GetNumMessagesDiscardedByMessageCountLimit();
    if (discarded > _discardedValidationMessages)
    {
        _discardedValidationMessages = discarded;
        sink.report(validation_backend::DX12, validation_severity::FAILURE, "info-queue-overflow",
                    "the info queue discarded messages, validation results are incomplete");
    }
}

pipeline_state_handle dx_dynamic_rhi::createPSO(const pipeline_state_desc& desc)
{
    const render_pass_name passName = desc.pass;

    pipeline_state_handle pso_handle(static_cast<u32>(_pipelineStates.size() + 1));

    {
        auto pair = _pipelineStates.emplace(pso_handle.get(), _deviceHandle);
        assert(pair.second);

        dx_pipeline_state& pso = pair.first->second;

        dx_pipeline_state_desc init_desc;

        init_desc.depthFormat = mDepthFormat;
        init_desc.pass = passName;

        // deferred_lighting reads gFrame (b0) in PS only; other passes read it in VS.
        const D3D12_SHADER_VISIBILITY viewCbvVisibility =
            (passName == render_pass_name::DEFERRED_LIGHTING_PASS)
                ? D3D12_SHADER_VISIBILITY_ALL
                : D3D12_SHADER_VISIBILITY_VERTEX;
        init_desc.layouts.emplace_back().InitAsConstantBufferView(
            (u32)shader_binding::VIEW,
            0,
            D3D12_ROOT_DESCRIPTOR_FLAG_NONE,
            viewCbvVisibility);

        init_desc.layouts.emplace_back().InitAsConstantBufferView(
            (u32)shader_binding::OBJECT,
            0,
            D3D12_ROOT_DESCRIPTOR_FLAG_NONE,
            D3D12_SHADER_VISIBILITY_VERTEX);

        init_desc.layouts.emplace_back().InitAsConstantBufferView(
            (u32)shader_binding::MATERIAL,
            0,
            D3D12_ROOT_DESCRIPTOR_FLAG_NONE,
            D3D12_SHADER_VISIBILITY_ALL);

        init_desc.layouts.emplace_back().InitAsConstantBufferView(
            (u32)shader_binding::LIGHT,
            0,
            D3D12_ROOT_DESCRIPTOR_FLAG_NONE,
            D3D12_SHADER_VISIBILITY_ALL);

        // `ranges[]` order must match `InitAsDescriptorTable` / `shader_binding` after the CBVs.
        // HLSL registers: classic t0/t1/s0/s1, g-buffer t3-t6/s3, bindless t7/s7 (must not overlap t2-t6).
        CD3DX12_DESCRIPTOR_RANGE1 ranges[11];
        ranges[0].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV,     1, 0, 0, D3D12_DESCRIPTOR_RANGE_FLAG_NONE);
        ranges[1].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV,     1, 1, 0, D3D12_DESCRIPTOR_RANGE_FLAG_NONE);
        ranges[2].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 1, 0, 0, D3D12_DESCRIPTOR_RANGE_FLAG_NONE);
        ranges[3].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 1, 1, 0, D3D12_DESCRIPTOR_RANGE_FLAG_NONE);
        ranges[4].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, static_cast<UINT>(g_maxTexturesCount), 7, 0, D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE);
        ranges[5].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, static_cast<UINT>(g_maxSamplersCount), 7, 0, D3D12_DESCRIPTOR_RANGE_FLAG_DESCRIPTORS_VOLATILE);
        ranges[6].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV,     1, 3, 0, D3D12_DESCRIPTOR_RANGE_FLAG_NONE);
        ranges[7].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV,     1, 4, 0, D3D12_DESCRIPTOR_RANGE_FLAG_NONE);
        ranges[8].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV,     1, 5, 0, D3D12_DESCRIPTOR_RANGE_FLAG_NONE);
        ranges[9].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SRV,     1, 6, 0, D3D12_DESCRIPTOR_RANGE_FLAG_NONE);
        ranges[10].Init(D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, 1, 3, 0, D3D12_DESCRIPTOR_RANGE_FLAG_NONE);

        init_desc.layouts.emplace_back().InitAsDescriptorTable(1, &ranges[0], D3D12_SHADER_VISIBILITY_PIXEL);
        init_desc.layouts.emplace_back().InitAsDescriptorTable(1, &ranges[1], D3D12_SHADER_VISIBILITY_PIXEL);
        init_desc.layouts.emplace_back().InitAsDescriptorTable(1, &ranges[2], D3D12_SHADER_VISIBILITY_PIXEL);
        init_desc.layouts.emplace_back().InitAsDescriptorTable(1, &ranges[3], D3D12_SHADER_VISIBILITY_PIXEL);
        init_desc.layouts.emplace_back().InitAsDescriptorTable(1, &ranges[4], D3D12_SHADER_VISIBILITY_PIXEL);
        init_desc.layouts.emplace_back().InitAsDescriptorTable(1, &ranges[5], D3D12_SHADER_VISIBILITY_PIXEL);
        if (passName == render_pass_name::DEFERRED_LIGHTING_PASS)
        {
            init_desc.layouts.emplace_back().InitAsDescriptorTable(1, &ranges[6], D3D12_SHADER_VISIBILITY_PIXEL);
            init_desc.layouts.emplace_back().InitAsDescriptorTable(1, &ranges[7], D3D12_SHADER_VISIBILITY_PIXEL);
            init_desc.layouts.emplace_back().InitAsDescriptorTable(1, &ranges[8], D3D12_SHADER_VISIBILITY_PIXEL);
            init_desc.layouts.emplace_back().InitAsDescriptorTable(1, &ranges[9], D3D12_SHADER_VISIBILITY_PIXEL);
            init_desc.layouts.emplace_back().InitAsDescriptorTable(1, &ranges[10], D3D12_SHADER_VISIBILITY_PIXEL);
        }

        if (desc.useVertexIndexBuffers)
        {
            init_desc.vertexLayouts.push_back({ "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(vertex, position), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 });
            init_desc.vertexLayouts.push_back({ "NORMAL", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(vertex, normal), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 });
            init_desc.vertexLayouts.push_back({ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(vertex, texCoords), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 });
            init_desc.vertexLayouts.push_back({ "COLOR",    0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(vertex, color), D3D12_INPUT_CLASSIFICATION_PER_VERTEX_DATA, 0 });
        }
        pso.init(desc.shaderName, init_desc);

        std::printf("PSO %u created successfully\n", pso_handle.get());
    }

    return pso_handle;
}

render_target_handle dx_dynamic_rhi::createRenderTarget(u32 width, u32 height, render_target_type rt_type, u32 count, bool skip_resources)
{
    auto& rt = _renderTargets.emplace_back();
    render_target_handle rt_handle(static_cast<u32>(_renderTargets.size()));

    if (skip_resources)
    {
        rt.bSwapChain = true;
        rt.bColor = true;
        std::printf("Render Target %u created (skip_resources)\n", rt_handle.get());
        return rt_handle;
    }

    const bool bUseColor = (rt_type == render_target_type::COLOR);
    const bool bUseDepth = (rt_type == render_target_type::DEPTH);
    const bool bShaderRead = true;

    u32 srvColorIndex = 0, srvDepthIndex = 0;
    if (bUseColor)
        srvColorIndex = srvHeapDesc.allocateResource(count);
    if (bUseDepth)
        srvDepthIndex = srvHeapDesc.allocateResource(count);

    dx_render_target_desc init_desc {
        .count = count,
        .width = width,
        .height = height,
        .bSwapChain = false,
        .bUseColor = bUseColor,
        .colorFormat = mColorFormat,
        .bColorShaderRead = bShaderRead,
        .ColorSRVHeadIndex = srvColorIndex,
        .bUseDepth = bUseDepth,
        .depthFormat = mDepthFormat,
        .bDepthShaderRead = bShaderRead,
        .DepthSRVHeadIndex = srvDepthIndex,
        .resourceHeap = srvHeapDesc.resourceHeap,
    };
    rt.init(_deviceHandle, init_desc);

    std::printf("Render Target %u created successfully\n", rt_handle.get());

    return rt_handle;
}

mesh_handle dx_dynamic_rhi::createMesh(mesh* msh)
{
    assert(msh != nullptr);
    u32 meshHash = msh->getHash();

    auto it = _meshes.find(meshHash);
    if (it != _meshes.end()) {
        return mesh_handle(it->first);
    }

    auto pair = _meshes.emplace(meshHash, dx_mesh());
    assert(pair.second);

    dx_mesh& dxmsh = pair.first->second;

    dxmsh.init(_deviceHandle, msh);

    std::printf("Mesh %u created successfully\n", meshHash);

    return mesh_handle(meshHash);
}

sampler_handle dx_dynamic_rhi::createSampler(const sampler_desc& desc, resource_binding_mode binding_mode)
{
    auto& smpl = _samplers.emplace_back();

    if (binding_mode == resource_binding_mode::BINDLESS)
    {
        constexpr u32 kBindlessSamplerCpuIndex = 0;
        smpl.init(_deviceHandle, samplerHeapDesc.resourceHeap, kBindlessSamplerCpuIndex, desc);
        samplerHeapDesc.copyBindlessSamplerFromResourceToStable(kBindlessSamplerCpuIndex);
    }
    else
    {
        smpl.init(_deviceHandle, samplerHeapDesc.resourceHeap, samplerHeapDesc.allocateResource(1), desc);
    }

    sampler_handle smpl_handle(static_cast<u32>(_samplers.size()));
    std::printf("Sampler %d created successfully\n", smpl_handle.get());

    return smpl_handle;
}
            
texture_handle dx_dynamic_rhi::createTexture(texture* tex)
{
    assert(tex);
    u32 texHash = tex->getHash();

    auto it = _textures.find(texHash);
    if (it != _textures.end()) {
        return texture_handle(it->first);
    }

    auto pair = _textures.emplace(texHash, dx_texture());
    assert(pair.second);

    dx_texture& dxtex = pair.first->second;
    if (tex->getResourceBindingMode() == resource_binding_mode::BINDLESS)
    {
        assert(_nextBindlessTextureSlot < g_maxTexturesCount);
        const u32 slot = _nextBindlessTextureSlot++;
        tex->setBindlessTextureSlot(slot);
        dxtex.bindlessSlot = slot;
        dxtex.init(_deviceHandle, srvHeapDesc.resourceHeap, slot, tex);
    }
    else
    {
        tex->setBindlessTextureSlot(std::numeric_limits<u32>::max());
        dxtex.bindlessSlot = std::numeric_limits<u32>::max();
        dxtex.init(_deviceHandle, srvHeapDesc.resourceHeap, srvHeapDesc.allocateResource(1), tex);
    }
    std::printf("Texture %u created successfully\n", texHash);

    return texture_handle(texHash);
}

void dx_dynamic_rhi::loadTextureToGPU(const texture_handle& tex_handle, u32 frameIndex)
{
    auto it = _textures.find(tex_handle.get());
    if (it == _textures.end()) {
        return;
    }

    dx_texture& dxtex = it->second;
    uploadTextureToGpu(dxtex, frameIndex);
    if (dxtex.bindlessSlot != std::numeric_limits<u32>::max())
    {
        srvHeapDesc.copyBindlessSrvFromResourceToSlot(dxtex.index, dxtex.bindlessSlot);
    }
    std::printf("Texture %u loaded successfully\n", tex_handle.get());
}

uniform_buffer_handle dx_dynamic_rhi::createUniformBuffer(size_t bufferSize, u32 count, shader_binding_stage stage)
{
    dx_buffer& buffer = _uniformBuffers.emplace_back();
    buffer.init(_deviceHandle, getAlignedUniformBufferSize(bufferSize), count);

    uniform_buffer_handle ub_handle(static_cast<u32>(_uniformBuffers.size()));
    std::printf("Uniform buffer %d created successfully\n", ub_handle.get());

    return ub_handle;
}

uniform_buffer_allocation dx_dynamic_rhi::getUniformBufferMemory(const uniform_buffer_handle& ub_handle, size_t alignedSize, size_t offset)
{
    if (!ub_handle.is_valid())
    {
        throw std::runtime_error("failed to get uniform buffer memory! ub is null!");
    }

    auto& buffer = _uniformBuffers[ub_handle.as_index()];

    if (offset + alignedSize > buffer.getSize())
    {
        throw std::runtime_error("failed to get uniform buffer memory! requested size exceeds buffer size");
    }

    uniform_buffer_allocation allocation{
        .handle = ub_handle,
        .offset = offset,
        .memoryPtr = buffer.getMappedData() + offset,
    };
    return allocation;
}

void dx_dynamic_rhi::createInstance()
{
    UINT createFactoryFlags = 0;
    if (_initDesc.validation != rhi_validation_level::OFF)
    {
        createFactoryFlags = DXGI_CREATE_FACTORY_DEBUG;
    }
    ThrowIfFailed(CreateDXGIFactory2(createFactoryFlags, IID_PPV_ARGS(&_DXGIFactory)), "Failed Create Factory");

    std::printf("IDXGIFactory4 created successfully\n");
}

void dx_dynamic_rhi::createDevice()
{
    const bool wantValidation = _initDesc.validation != rhi_validation_level::OFF;
    const bool wantGpuValidation = _initDesc.validation == rhi_validation_level::GPU;

    if (wantValidation)
    {
        Com<ID3D12Debug> debugController;
        if (SUCCEEDED(D3D12GetDebugInterface(IID_PPV_ARGS(&debugController))))
        {
            debugController->EnableDebugLayer();
            _validationStatus.effective = rhi_validation_level::ON;

            Com<ID3D12Debug1> debugController1;
            if (wantGpuValidation)
            {
                if (SUCCEEDED(debugController.As(&debugController1)))
                {
                    debugController1->SetEnableGPUBasedValidation(TRUE);
                    _validationStatus.effective = rhi_validation_level::GPU;
                }
                else
                {
                    _validationStatus.detail = "ID3D12Debug1 is not available, GPU-based validation is off";
                }
            }
        }
        else
        {
            _validationStatus.detail = "D3D12 debug layer is not available";
        }
    }

    D3D_FEATURE_LEVEL featureLevel = D3D_FEATURE_LEVEL_11_0;
    Com<IDXGIAdapter1> adapter;
    for (UINT adapterIndex = 0; DXGI_ERROR_NOT_FOUND != _DXGIFactory->EnumAdapters1(adapterIndex, &adapter); adapterIndex++)
	{
		DXGI_ADAPTER_DESC1 desc;
		adapter->GetDesc1(&desc);

		if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
		{
			// Don't select the Basic Render Driver adapter.
			continue;
		}

		if (SUCCEEDED(D3D12CreateDevice(adapter.Get(), featureLevel, _uuidof(ID3D12Device), nullptr)))
		{
			break;
		}
	}

    _device = std::make_unique<dx_device>(adapter.Get());
    _device->createLogicalDevice(featureLevel);

    _deviceHandle = _device->getDevice();

    if (_validationStatus.effective != rhi_validation_level::OFF && SUCCEEDED(_deviceHandle.As(&_infoQueue)))
    {
        const BOOL breakOnError = IsDebuggerPresent();
        _infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_CORRUPTION, breakOnError);
        _infoQueue->SetBreakOnSeverity(D3D12_MESSAGE_SEVERITY_ERROR, breakOnError);

        _infoQueue->SetMessageCountLimit(static_cast<UINT64>(-1));

        D3D12_MESSAGE_SEVERITY Severities[] =
        {
            D3D12_MESSAGE_SEVERITY_INFO
        };

        D3D12_INFO_QUEUE_FILTER NewFilter = {};
        NewFilter.DenyList.NumSeverities = _countof(Severities);
        NewFilter.DenyList.pSeverityList = Severities;

        ThrowIfFailed(_infoQueue->PushStorageFilter(&NewFilter), "Failed Push Debug Info");

        validation_sink& sink = validation_sink::instance();
        sink.suppress({ validation_backend::DX12,
                        std::to_string(D3D12_MESSAGE_ID_CLEARRENDERTARGETVIEW_MISMATCHINGCLEARVALUE),
                        "carried over from the previous hard-coded deny list, not re-audited" });
        sink.suppress({ validation_backend::DX12,
                        std::to_string(D3D12_MESSAGE_ID_MAP_INVALID_NULLRANGE),
                        "carried over from the previous hard-coded deny list, not re-audited" });
        sink.suppress({ validation_backend::DX12,
                        std::to_string(D3D12_MESSAGE_ID_UNMAP_INVALID_NULLRANGE),
                        "carried over from the previous hard-coded deny list, not re-audited" });
    }

    D3D12_COMMAND_QUEUE_DESC queueDesc = {};
    queueDesc.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE;
    queueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;

    ThrowIfFailed(_deviceHandle->CreateCommandQueue(&queueDesc, IID_PPV_ARGS(_commandQueue.ReleaseAndGetAddressOf())), "Failed Create Command Queue");
	_commandQueue->SetName(L"Command Queue");

    std::printf("ID3D12CommandQueue created successfully\n");
}

void dx_dynamic_rhi::createSyncObjects()
{
	ThrowIfFailed(_deviceHandle->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "Failed Create Fence");

	fenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
	if (fenceEvent == nullptr)
	{
		ThrowIfFailed(HRESULT_FROM_WIN32(GetLastError()), " Failed Create Event");
	}

    std::printf("ID3D12Fence created successfully\n");
}

void dx_dynamic_rhi::createCommandBufferPool()
{
    commandPool.init(_deviceHandle);

	ThrowIfFailed(_deviceHandle->CreateCommandList(0,D3D12_COMMAND_LIST_TYPE_DIRECT, commandPool.commandAllocators[0].Get(), nullptr, IID_PPV_ARGS(commandBuffer.ReleaseAndGetAddressOf())),
        "Failed Create Command List"
    );
	ThrowIfFailed(commandBuffer->Close(), "Failed Close Command List");
	commandBuffer->SetName(L"Command List");

    std::printf("ID3D12GraphicsCommandList created successfully\n");
}

void dx_dynamic_rhi::createDescriptorHeaps()
{
    srvHeapDesc.init(
        _deviceHandle,
        g_maxTexturesCount,
        g_maxTexturesCount,
        dx_dynamic_srv_descriptor_budget(),
        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
    samplerHeapDesc.init(
        _deviceHandle,
        g_maxSamplersCount,
        g_maxSamplersCount,
        dx_dynamic_sampler_descriptor_budget(),
        D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
}

void dx_dynamic_rhi::uploadTextureToGpu(dx_texture& tex, u32 frameIndex)
{
    u32 currentFrame = frameIndex % g_framesInFlight;

    // TODO: Upload several textures during the cmd

    ThrowIfFailed(commandPool.commandAllocators[currentFrame]->Reset(), "Failed Reset Command Allocator");
    ThrowIfFailed(commandBuffer->Reset(commandPool.commandAllocators[currentFrame].Get(), nullptr), "Failed Reset Command Buffer");
    
    D3D12_SUBRESOURCE_DATA subresource{};
    subresource.pData = tex.texLink->getResource();
    subresource.RowPitch = tex.width * tex.bytesPerPixel;
    subresource.SlicePitch = subresource.RowPitch * tex.height;

    UpdateSubresources(
        commandBuffer.Get(),
        tex.texResource.Get(),
        tex.stgBuffer.Get(),
        0,
        0,
        1,
        &subresource
    );

    D3D12_RESOURCE_BARRIER barrier = CD3DX12_RESOURCE_BARRIER::Transition(
            tex.texResource.Get(),
            D3D12_RESOURCE_STATE_COPY_DEST,
            D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE
        );

    commandBuffer->ResourceBarrier(1, &barrier);

    commandBuffer->Close();

    ID3D12CommandList* lists[] = { commandBuffer.Get() };
    _commandQueue->ExecuteCommandLists(1, lists);

    waitIdle();

    tex.free_staging();
}
