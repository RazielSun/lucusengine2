#pragma once

#include "dx_pch.hpp"

#include "dynamic_rhi.hpp"
#include "dx_device.hpp"
#include "dx_window_context.hpp"
#include "dx_pipeline_state.hpp"
#include "dx_buffer.hpp"
#include "dx_render_types.hpp"

namespace lucus
{
    class dx_dynamic_rhi : public dynamic_rhi
    {
        public:
            dx_dynamic_rhi();
            virtual ~dx_dynamic_rhi();

            virtual void init(const rhi_init_desc& desc) override;

            virtual window_context_handle createWindowContext(const window_handle& handle) override;
            virtual bool prepareWindowContext(const window_context_handle& handle) override;
            virtual void getWindowContextSize(const window_context_handle& handle, u32& width, u32& height) const override;
            virtual render_target_handle getWindowContextRenderTarget(const window_context_handle& handle, render_target_type rt_type) const override;
            virtual const window_gbuffer_targets& getWindowContextGBufferTargets(const window_context_handle& handle) const override;
            virtual void ensureDeferredGBufferTargets(const window_context_handle& ctx) override;

            virtual pipeline_state_handle createPSO(const pipeline_state_desc& desc) override;
            virtual render_target_handle createRenderTarget(u32 width, u32 height, render_target_type rt_type, u32 count = 1, bool skip_resources = false) override;

            virtual mesh_handle createMesh(mesh* msh) override;

            virtual sampler_handle createSampler(const sampler_desc& desc = {}, resource_binding_mode binding_mode = resource_binding_mode::BINDFULL) override;
            virtual texture_handle createTexture(texture* tex) override;
            virtual void loadTextureToGPU(const texture_handle& tex_handle, u32 frameIndex) override;

            virtual uniform_buffer_handle createUniformBuffer(size_t bufferSize, u32 count, shader_binding_stage stage = shader_binding_stage::VERTEX) override;
            virtual uniform_buffer_allocation getUniformBufferMemory(const uniform_buffer_handle& ub_handle, size_t alignedSize, size_t offset) override;

            virtual void execute(const window_context_handle& handle, u32 frameIndex, const gpu_command_buffer& cmd, image_capture* capture = nullptr) override;
            virtual void waitForFrame(u32 frameIndex) override;
            virtual void waitIdle() override;

        protected:
            void createInstance();
            void createDevice();
            void createCommandBufferPool();
            void createSyncObjects();
            void createDescriptorHeaps();

            void uploadTextureToGpu(dx_texture& tex, u32 frameIndex);

            void drainValidationMessages();

        private:
            struct frame_readback;

            void beginFrame(u32 frameIndex);
            void recordCommands(const dx_window_context& ctx, u32 frameIndex, const gpu_command_buffer& cmd);
            void submitFrame();
            void resizeWindowContext(dx_window_context& ctx);

            void prepareFrameCapture(const dx_window_context& ctx, image_capture& capture, frame_readback& readback);
            void recordFrameCapture(const dx_window_context& ctx, const frame_readback& readback);
            void completeFrameCapture(const frame_readback& readback, image_capture& capture);

            Com<IDXGIFactory4> _DXGIFactory;

            std::unique_ptr<dx_device> _device;
            Com<ID3D12Device> _deviceHandle;

            Com<ID3D12CommandQueue> _commandQueue;

            Com<ID3D12InfoQueue> _infoQueue;
            UINT64 _discardedValidationMessages { 0 };

            DXGI_FORMAT mColorFormat { DXGI_FORMAT_R8G8B8A8_UNORM };
            DXGI_FORMAT mDepthFormat { DXGI_FORMAT_D32_FLOAT };
            std::vector<dx_window_context> _contexts;

            std::vector<dx_render_target> _renderTargets;

            std::unordered_map<u32, dx_pipeline_state> _pipelineStates;

            std::unordered_map<u32, dx_mesh> _meshes;

            std::vector<dx_buffer> _uniformBuffers;

            std::unordered_map<u32, dx_texture> _textures;
            std::vector<dx_sampler> _samplers;

            dx_heap_descriptor srvHeapDesc;
            dx_heap_descriptor samplerHeapDesc;

            dx_commandbuffer_pool commandPool;
            Com<ID3D12GraphicsCommandList> commandBuffer;

            Com<ID3D12Fence> fence;
            uint64_t _nextFenceValue{1};
            void* fenceEvent = nullptr;

            u32 _nextBindlessTextureSlot{0};
    };
}
