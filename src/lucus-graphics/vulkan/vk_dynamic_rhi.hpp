#pragma once

#include "vk_pch.hpp"

#include "dynamic_rhi.hpp"

#include "vk_device.hpp"
#include "vk_buffer.hpp"
#include "vk_render_types.hpp"
#include "vk_window_context.hpp"
#include "vk_pipeline_state.hpp"

namespace lucus
{
    class vk_dynamic_rhi : public dynamic_rhi
    {
        public:
            vk_dynamic_rhi();
            virtual ~vk_dynamic_rhi() override;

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
            void createDebugMessenger();
            void destroyDebugMessenger();
            void createDevice();
            void createPasses();
            void createCommandBufferPool();
            
            void createDescriptorPool();
            void createDescriptorSetLayouts();
            void createPassPipelineLayouts();
            void createBindlessDescriptorSets();

            VkCommandBuffer beginSingleTimeCommands();
            void endSingleTimeCommands(VkCommandBuffer commandBuffer);

            void copyBuffer(VkBuffer srcBuffer, VkBuffer dstBuffer, VkDeviceSize size);
            void transitionImageLayout(VkImage image, VkFormat format, VkImageLayout oldLayout, VkImageLayout newLayout);
            void copyBufferToImage(VkBuffer buffer, VkImage image, uint32_t width, uint32_t height);

            VkDescriptorSetLayout findDescriptor(VkDescriptorType in_type, shader_binding_stage in_stage, bool in_bindless = false) const;

            const vk_framebuffer& findOrCreateFramebuffer(const vk_framebuffer_key& key);

        private:
            struct frame_readback;

            VkCommandBuffer beginFrame(vk_window_context& ctx, u32 frameIndex);
            void recordCommands(const vk_window_context& ctx, u32 currentFrame, VkCommandBuffer cmdBuffer, const gpu_command_buffer& cmd);
            void submitFrame(const vk_window_context& ctx, u32 frameIndex, VkCommandBuffer cmdBuffer);
            void presentFrame(vk_window_context& ctx);

            void recreateWindowContext(vk_window_context& ctx);
            void dropFramebuffersUsing(const render_target_handle& rt);

            void prepareFrameCapture(const vk_window_context& ctx, image_capture& capture, frame_readback& readback);
            void recordFrameCapture(const vk_window_context& ctx, VkCommandBuffer cmdBuffer, const image_capture& capture, const frame_readback& readback);
            void completeFrameCapture(u32 frameIndex, const frame_readback& readback, image_capture& capture);

            VkInstance _instance;
            VkDebugUtilsMessengerEXT _debugMessenger{ VK_NULL_HANDLE };

            std::unique_ptr<vk_device> _device;
            VkDevice _deviceHandle;

            VkPhysicalDeviceFeatures _enabledFeatures{};
            std::vector<const char*> _enabledDeviceExtensions;
            std::vector<const char*> _enabledInstanceExtensions;

            VkFormat colorFormat;
            VkFormat depthFormat;
            bool bPassesInitialized{false};
            std::vector<vk_render_pass> _renderPasses;

            std::vector<vk_window_context> _contexts;

            std::vector<vk_render_target> _renderTargets;
            std::unordered_map<u64, vk_framebuffer> _framebuffers;
            
            vk_commandbuffer_pool _commandbuffer_pool;

            VkQueue _graphicsQueue;

            std::unordered_map<u32, vk_pipeline_state> _pipelineStates;

            static constexpr size_t kRenderPassPipelineLayoutCount = 4;
            std::array<vk_pipeline_layout, kRenderPassPipelineLayoutCount> _passPipelineLayouts{};
            VkPipelineLayout _activePassPipelineLayout{ VK_NULL_HANDLE };

            std::unordered_map<u32, vk_mesh> _meshes;

            std::vector<vk_sampler> _samplers;
            std::unordered_map<u32, vk_texture> _textures;

            std::vector<vk_buffer> _uniformBuffers;

            std::vector<vk_descriptor> _descriptors;
            VkDescriptorPool _descriptorPool{ VK_NULL_HANDLE };
            std::array<VkDescriptorSet, g_framesInFlight> _bindlessDescriptorSets{};
            std::array<VkDescriptorSet, g_framesInFlight> _bindlessSamplerDescriptorSets{};
            VkDescriptorPool _bindlessDescriptorPool{ VK_NULL_HANDLE };
            std::array<vk_frame_sync, g_framesInFlight> frameSync{};

            u32 _nextBindlessTextureSlot{0};
            void writeTextureToAllBindlessDescriptorFrames(const vk_texture& vktex) const;
            void writeSamplerToBindlessSlot0(VkSampler vkSampler) const;
    };
}
