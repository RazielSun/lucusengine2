#pragma once

#include "m_pch.hpp"

#include "dynamic_rhi.hpp"
#include "m_render_types.hpp"
#include "m_device.hpp"
#include "m_buffer.hpp"
#include "m_window_context.hpp"
#include "m_pipeline_state.hpp"

namespace lucus
{
    struct gpu_render_pass_begin_command;

    class m_dynamic_rhi : public dynamic_rhi
    {
        public:
            m_dynamic_rhi();
            virtual ~m_dynamic_rhi() override;

            virtual void init(const rhi_init_desc& desc) override;

            virtual window_context_handle createWindowContext(const window_handle& handle) override;
            virtual bool prepareWindowContext(const window_context_handle& handle) override;
            virtual void getWindowContextSize(const window_context_handle& handle, u32& width, u32& height) const override;
            virtual render_target_handle getWindowContextRenderTarget(const window_context_handle& handle, render_target_type rt_type) const override;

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
            void createDevice();

            void uploadTextureToGpu(m_texture& tex);

            id<MTLTexture> renderTargetTexture(const render_target_handle& rt_handle, const m_window_context& ctx, u32 frameIndex) const;
            MTLRenderPassDescriptor* makeRenderPassDescriptor(const gpu_render_pass_begin_command& cmd, const m_window_context& ctx, u32 frameIndex) const;

        private:
            struct frame_readback;

            id<MTLCommandBuffer> createFrameCommandBuffer(dispatch_semaphore_t frameSemaphore);
            void recordCommands(const m_window_context& ctx, u32 currentFrame, id<MTLCommandBuffer> currentBuffer, const gpu_command_buffer& cmd);

            void prepareFrameCapture(id<MTLTexture> source, image_capture& capture, frame_readback& readback);
            void recordFrameCapture(id<MTLCommandBuffer> currentBuffer, id<MTLTexture> source, const image_capture& capture, const frame_readback& readback);
            void completeFrameCapture(id<MTLCommandBuffer> currentBuffer, const frame_readback& readback, image_capture& capture);

            std::unique_ptr<m_device> _device;
            id<MTLDevice> _deviceHandle;

            std::vector<m_window_context> _contexts;

            std::vector<m_render_target> _renderTargets;

            m_shader_library_cache _shaderLibraries;

            std::unordered_map<u32, m_pipeline_state> _pipelineStates;

            std::unordered_map<u32, m_mesh> _meshes;

            std::vector<m_sampler> _samplers;
            std::unordered_map<u32, m_texture> _textures;

            std::vector<m_buffer> _uniformBuffers;

            std::array<std::vector<id<MTLCommandBuffer>>, g_framesInFlight> _frameCommandBuffers;
    };
}
