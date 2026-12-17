#include "vk_dynamic_rhi.hpp"

#include "engine_info.hpp"
#include "window_manager.hpp"

#include "command_buffer.hpp"
#include "material.hpp"
#include "mesh.hpp"
#include "texture.hpp"
#include "vk_pipeline_state.hpp"
#include "vk_utils.hpp"
#include "validation_sink.hpp"
#include "image_capture.hpp"

#include "glfw_include.hpp"

namespace lucus
{
    std::shared_ptr<dynamic_rhi> create_dynamic_rhi()
    {
        return std::make_shared<vk_dynamic_rhi>();
    }
}

using namespace lucus;

struct vk_dynamic_rhi::frame_readback
{
    vk_buffer buffer;
    bool bgra{false};

    frame_readback() = default;
    frame_readback(const frame_readback&) = delete;
    frame_readback& operator=(const frame_readback&) = delete;

    ~frame_readback()
    {
        buffer.unmap();
        buffer.cleanup();
    }
};

namespace
{
    validation_severity toValidationSeverity(VkDebugUtilsMessageSeverityFlagBitsEXT severity)
    {
        if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
            return validation_severity::FAILURE;
        if (severity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
            return validation_severity::WARNING;
        return validation_severity::INFO;
    }

    VKAPI_ATTR VkBool32 VKAPI_CALL debugMessengerCallback(
        VkDebugUtilsMessageSeverityFlagBitsEXT severity,
        VkDebugUtilsMessageTypeFlagsEXT /*types*/,
        const VkDebugUtilsMessengerCallbackDataEXT* data,
        void* /*userData*/)
    {
        const char* id = (data && data->pMessageIdName) ? data->pMessageIdName : "";
        const char* message = (data && data->pMessage) ? data->pMessage : "";

        validation_sink::instance().report(validation_backend::VULKAN,
                                           toValidationSeverity(severity),
                                           id,
                                           message);
        return VK_FALSE;
    }

    VkDebugUtilsMessengerCreateInfoEXT makeDebugMessengerCreateInfo()
    {
        return VkDebugUtilsMessengerCreateInfoEXT{
            .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT,
            .messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT |
                               VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT,
            .messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT |
                           VK_DEBUG_UTILS_MESSAGE_TYPE_PERFORMANCE_BIT_EXT,
            .pfnUserCallback = debugMessengerCallback
        };
    }

    std::vector<VkExtensionProperties> enumerateInstanceExtensions(const char* layerName)
    {
        uint32_t count = 0;
        vkEnumerateInstanceExtensionProperties(layerName, &count, nullptr);
        std::vector<VkExtensionProperties> extensions(count);
        vkEnumerateInstanceExtensionProperties(layerName, &count, extensions.data());
        return extensions;
    }

    bool instanceLayerAvailable(const char* name)
    {
        uint32_t count = 0;
        vkEnumerateInstanceLayerProperties(&count, nullptr);
        std::vector<VkLayerProperties> layers(count);
        vkEnumerateInstanceLayerProperties(&count, layers.data());

        for (const VkLayerProperties& layer : layers)
        {
            if (strcmp(layer.layerName, name) == 0)
                return true;
        }
        return false;
    }

    bool instanceExtensionAvailable(const std::vector<VkExtensionProperties>& available, const char* name)
    {
        for (const VkExtensionProperties& extension : available)
        {
            if (strcmp(extension.extensionName, name) == 0)
                return true;
        }
        return false;
    }
}

vk_dynamic_rhi::vk_dynamic_rhi()
{
}

vk_dynamic_rhi::~vk_dynamic_rhi()
{
    vkDestroyDescriptorPool(_deviceHandle, _descriptorPool, nullptr);
    vkDestroyDescriptorPool(_deviceHandle, _bindlessDescriptorPool, nullptr);
    for (auto& desc : _descriptors)
    {
        desc.cleanup();
    }
    _descriptors.clear();

    for (auto& buffer : _uniformBuffers) {
        buffer.cleanup();
    }
    _uniformBuffers.clear();

    for (auto& tex : _textures)
    {
        tex.second.cleanup();
    }
    _textures.clear();

    for (auto& smpl: _samplers)
    {
        smpl.cleanup();
    }
    _samplers.clear();

    for (auto& mesh : _meshes) {
        mesh.second.cleanup();
    }
    _meshes.clear();

    _pipelineStates.clear();

    for (auto& pl : _passPipelineLayouts) {
        pl.cleanup();
    }

    for (auto& rt : _renderTargets)
    {
        rt.cleanup();
    }
    _renderTargets.clear();

    for (auto& fb_pair : _framebuffers)
    {
        fb_pair.second.cleanup();
    }
    _framebuffers.clear();

    _commandbuffer_pool.cleanup();

    for (auto& frame_sync : frameSync)
    {
        frame_sync.cleanup();
    }
    
    for (auto& ctx : _contexts) {
        ctx.cleanup();
    }
    _contexts.clear();
    _contextHandles.clear();

    for (auto& pass : _renderPasses)
    {
        pass.cleanup();
    }
    _renderPasses.clear();

    _device.reset();

    destroyDebugMessenger();

    vkDestroyInstance(_instance, nullptr);
}

void vk_dynamic_rhi::init(const rhi_init_desc& desc)
{
    beginValidationSetup(desc);

    createInstance();
    createDevice();
    createCommandBufferPool();

    for (auto& frame_sync : frameSync)
    {
        frame_sync.init(_deviceHandle);
    }
    
    createDescriptorPool();
    createDescriptorSetLayouts();
    createPassPipelineLayouts();
    createBindlessDescriptorSets();

    finishValidationSetup();
}

void vk_dynamic_rhi::createInstance()
{
    engine_info& engine_info = engine_info::instance();

    VkApplicationInfo appInfo{
		.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO,
		.pApplicationName = engine_info.name().c_str(),
		.pEngineName = engine_info.name().c_str(),
		.apiVersion = VK_API_VERSION_1_1
	};

    VkInstanceCreateInfo instanceCreateInfo{
		.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO,
		.pApplicationInfo = &appInfo
	};

    uint32_t glfwExtensionCount = 0;
    const char** glfwExtensions = glfwGetRequiredInstanceExtensions(&glfwExtensionCount);
    std::printf("RequiredInstanceExtensions = %d\n", glfwExtensionCount);
    for (uint32_t i = 0; i < glfwExtensionCount; i++) {
        std::printf("  %s\n", glfwExtensions[i]);
    }

    _enabledInstanceExtensions.assign(glfwExtensions, glfwExtensions + glfwExtensionCount);

    const char* validationLayerName = "VK_LAYER_KHRONOS_validation";

    const bool wantValidation = _initDesc.validation != rhi_validation_level::OFF;
    const bool wantGpuValidation = _initDesc.validation == rhi_validation_level::GPU;
    const bool validationLayerPresent = wantValidation && instanceLayerAvailable(validationLayerName);

    std::vector<VkExtensionProperties> availableExtensions = enumerateInstanceExtensions(nullptr);
    if (validationLayerPresent)
    {
        const std::vector<VkExtensionProperties> layerExtensions = enumerateInstanceExtensions(validationLayerName);
        availableExtensions.insert(availableExtensions.end(), layerExtensions.begin(), layerExtensions.end());
    }

    const bool debugUtilsAvailable = wantValidation &&
        instanceExtensionAvailable(availableExtensions, VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    const bool validationFeaturesAvailable = wantGpuValidation &&
        instanceExtensionAvailable(availableExtensions, VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);

    if (debugUtilsAvailable) {
        _enabledInstanceExtensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
    }
    if (validationFeaturesAvailable) {
        _enabledInstanceExtensions.push_back(VK_EXT_VALIDATION_FEATURES_EXTENSION_NAME);
    }

    instanceCreateInfo.enabledExtensionCount = static_cast<uint32_t>(_enabledInstanceExtensions.size());
    instanceCreateInfo.ppEnabledExtensionNames = _enabledInstanceExtensions.data();

    VkDebugUtilsMessengerCreateInfoEXT debugCreateInfo = makeDebugMessengerCreateInfo();

    const VkValidationFeatureEnableEXT enabledValidationFeatures[] = {
        VK_VALIDATION_FEATURE_ENABLE_GPU_ASSISTED_EXT,
        VK_VALIDATION_FEATURE_ENABLE_SYNCHRONIZATION_VALIDATION_EXT
    };
    VkValidationFeaturesEXT validationFeatures{
        .sType = VK_STRUCTURE_TYPE_VALIDATION_FEATURES_EXT,
        .enabledValidationFeatureCount = static_cast<uint32_t>(std::size(enabledValidationFeatures)),
        .pEnabledValidationFeatures = enabledValidationFeatures
    };

    if (wantValidation)
    {
        if (!validationLayerPresent) {
            _validationStatus.detail = "VK_LAYER_KHRONOS_validation is not present";
        } else if (!debugUtilsAvailable) {
            _validationStatus.detail = "VK_EXT_debug_utils is not present, messages cannot be collected";
        } else {
            instanceCreateInfo.ppEnabledLayerNames = &validationLayerName;
            instanceCreateInfo.enabledLayerCount = 1;
            instanceCreateInfo.pNext = &debugCreateInfo;

            _validationStatus.effective = rhi_validation_level::ON;

            if (wantGpuValidation)
            {
                if (validationFeaturesAvailable) {
                    debugCreateInfo.pNext = &validationFeatures;
                    _validationStatus.effective = rhi_validation_level::GPU;
                } else {
                    _validationStatus.detail = "VK_EXT_validation_features is not present, GPU-assisted validation is off";
                }
            }
        }
    }

    VkResult result = vkCreateInstance(&instanceCreateInfo, nullptr, &_instance);
    if (result != VK_SUCCESS) {
        throw std::runtime_error("failed to create instance!");
    }

    std::printf("VkInstance created successfully\n");

    createDebugMessenger();
}

void vk_dynamic_rhi::createDebugMessenger()
{
    if (_validationStatus.effective == rhi_validation_level::OFF)
        return;

    auto create = reinterpret_cast<PFN_vkCreateDebugUtilsMessengerEXT>(
        vkGetInstanceProcAddr(_instance, "vkCreateDebugUtilsMessengerEXT"));
    if (!create) {
        _validationStatus.effective = rhi_validation_level::OFF;
        _validationStatus.detail = "vkCreateDebugUtilsMessengerEXT could not be resolved";
        return;
    }

    const VkDebugUtilsMessengerCreateInfoEXT createInfo = makeDebugMessengerCreateInfo();
    if (create(_instance, &createInfo, nullptr, &_debugMessenger) != VK_SUCCESS) {
        _debugMessenger = VK_NULL_HANDLE;
        _validationStatus.effective = rhi_validation_level::OFF;
        _validationStatus.detail = "vkCreateDebugUtilsMessengerEXT failed";
    }
}

void vk_dynamic_rhi::destroyDebugMessenger()
{
    if (_debugMessenger == VK_NULL_HANDLE)
        return;

    auto destroy = reinterpret_cast<PFN_vkDestroyDebugUtilsMessengerEXT>(
        vkGetInstanceProcAddr(_instance, "vkDestroyDebugUtilsMessengerEXT"));
    if (destroy) {
        destroy(_instance, _debugMessenger, nullptr);
    }
    _debugMessenger = VK_NULL_HANDLE;
}

void vk_dynamic_rhi::createDevice()
{
    uint32_t gpuCount = 0;
    vkEnumeratePhysicalDevices(_instance, &gpuCount, nullptr);
    if (gpuCount == 0) {
        throw std::runtime_error("failed to find GPUs with Vulkan support!");
    }

    std::vector<VkPhysicalDevice> physicalDevices(gpuCount);
    if (vkEnumeratePhysicalDevices(_instance, &gpuCount, physicalDevices.data()) != VK_SUCCESS) {
        throw std::runtime_error("failed to enumerate physical devices!");
    }

    uint32_t selectedDevice = 0;

    // TODO: Device suitability checks

    VkPhysicalDevice physicalDevice = physicalDevices[selectedDevice];

    _device = std::make_unique<vk_device>(physicalDevice);

    _device->createLogicalDevice(_enabledFeatures, _enabledDeviceExtensions);
    _deviceHandle = _device->getDevice();

    vkGetDeviceQueue(_deviceHandle, _device->queueFamilyIndices.graphics, 0, &_graphicsQueue);

    depthFormat = utils::findDepthFormat(physicalDevice);
}

void vk_dynamic_rhi::createPasses()
{
    vk_render_pass_desc fwd_desc{
        .name = render_pass_name::FORWARD_PASS,
        .colorAttachmentCount = 1,
        .depthAttachmentCount = 1,
        .depthFormat = depthFormat
    };
    fwd_desc.colorFormats[0] = colorFormat;
    _renderPasses.emplace_back().init(_deviceHandle, fwd_desc);

    vk_render_pass_desc shadow_desc{
        .name = render_pass_name::SHADOW_PASS,
        .colorAttachmentCount = 0,
        .depthAttachmentCount = 1,
        .depthFormat = depthFormat
    };
    _renderPasses.emplace_back().init(_deviceHandle, shadow_desc);

    vk_render_pass_desc gbuffer_desc{
        .name = render_pass_name::GBUFFER_PASS,
        .colorAttachmentCount = 3,
        .depthAttachmentCount = 1,
        .depthFormat = depthFormat
    };
    gbuffer_desc.colorFormats[0] = colorFormat;
    gbuffer_desc.colorFormats[1] = colorFormat;
    gbuffer_desc.colorFormats[2] = colorFormat;
    _renderPasses.emplace_back().init(_deviceHandle, gbuffer_desc);

    vk_render_pass_desc lighting_desc{
        .name = render_pass_name::DEFERRED_LIGHTING_PASS,
        .colorAttachmentCount = 1,
        .depthAttachmentCount = 1,
        .depthFormat = depthFormat
    };
    lighting_desc.colorFormats[0] = colorFormat;
    _renderPasses.emplace_back().init(_deviceHandle, lighting_desc);

    bPassesInitialized = true;
}

window_context_handle vk_dynamic_rhi::createWindowContext(const window_handle& handle)
{
    window* window = window_manager::instance().getWindow(handle);
	if (!window) {
		throw std::runtime_error("Invalid window handle provided to vk_swapchain::init");
	}

    auto& context = _contexts.emplace_back();
    context.init(_instance, _device->getGPU(), _deviceHandle, window);

    if (!bPassesInitialized)
    {
        colorFormat = context.selectedFormat.format;
        createPasses();
    }

    window_context_handle out_handle(static_cast<u32>(_contexts.size()));
    _contextHandles.push_back(out_handle);

    context.color_handle = createRenderTarget(
        context.swapChain.extent.width,
        context.swapChain.extent.height,
        render_target_type::COLOR,
        context.swapChain.imageCount,
        true);

    auto& rt = _renderTargets[context.color_handle.as_index()];
    context.init_images(rt);

    context.depth_handle = createRenderTarget(
        context.swapChain.extent.width,
        context.swapChain.extent.height,
        render_target_type::DEPTH,
        context.swapChain.imageCount,
        false);

    return out_handle;
}

bool vk_dynamic_rhi::prepareWindowContext(const window_context_handle& ctx_handle)
{
    if (!ctx_handle.is_valid() || ctx_handle.as_index() >= _contexts.size())
    {
        return false;
    }

    vk_window_context& ctx = _contexts[ctx_handle.as_index()];
    const VkExtent2D extent = ctx.currentWindowExtent();
    if (extent.width == 0 || extent.height == 0)
    {
        return false;
    }

    if (ctx.needsSwapchainRecreation())
    {
        recreateWindowContext(ctx);
    }
    return true;
}

void vk_dynamic_rhi::recreateWindowContext(vk_window_context& ctx)
{
    waitIdle();

    auto& color = _renderTargets[ctx.color_handle.as_index()];
    color.cleanup();
    ctx.createSwapchain();
    ctx.init_images(color);

    const VkExtent2D extent = ctx.swapChain.extent;
    _renderTargets[ctx.depth_handle.as_index()].resize(extent, ctx.swapChain.imageCount);

    std::vector<render_target_handle> resized{ ctx.color_handle, ctx.depth_handle };
    if (ctx.gbuffer.valid())
    {
        for (const auto& rt : { ctx.gbuffer.a, ctx.gbuffer.b, ctx.gbuffer.c, ctx.gbuffer.depth })
        {
            _renderTargets[rt.as_index()].resize(extent, g_framesInFlight);
            resized.push_back(rt);
        }
    }

    for (const auto& rt : resized)
    {
        dropFramebuffersUsing(rt);
    }
}

void vk_dynamic_rhi::dropFramebuffersUsing(const render_target_handle& rt)
{
    for (auto it = _framebuffers.begin(); it != _framebuffers.end();)
    {
        if (it->second.key.references(rt))
        {
            it->second.cleanup();
            it = _framebuffers.erase(it);
        }
        else
        {
            ++it;
        }
    }
}

void vk_dynamic_rhi::getWindowContextSize(const window_context_handle& ctx_handle, u32& width, u32& height) const
{
    width = 0, height = 0;
    if (!ctx_handle.is_valid())
    {
        throw std::runtime_error("getWindowContextSize:: we have invalid window context!");
    }

    const auto& ctx = _contexts[ctx_handle.as_index()];
    width = ctx.swapChain.extent.width;
    height = ctx.swapChain.extent.height;
}

render_target_handle vk_dynamic_rhi::getWindowContextRenderTarget(const window_context_handle& ctx_handle, render_target_type rt_type) const
{
    if (!ctx_handle.is_valid())
    {
        throw std::runtime_error("getWindowContextRenderTarget:: we have invalid window context!");
    }
    const auto& ctx = _contexts[ctx_handle.as_index()];
    
    if (rt_type == render_target_type::DEPTH)
    {
        return ctx.depth_handle;
    }
    return ctx.color_handle;
}

const window_gbuffer_targets& vk_dynamic_rhi::getWindowContextGBufferTargets(const window_context_handle& ctx_handle) const
{
    static const window_gbuffer_targets kEmpty{};
    if (!ctx_handle.is_valid())
    {
        return kEmpty;
    }
    return _contexts[ctx_handle.as_index()].gbuffer;
}

void vk_dynamic_rhi::ensureDeferredGBufferTargets(const window_context_handle& ctx_handle)
{
    if (!ctx_handle.is_valid())
    {
        return;
    }
    vk_window_context& ctx = _contexts[ctx_handle.as_index()];
    if (ctx.gbuffer.a.is_valid())
    {
        return;
    }

    const u32 gw = ctx.swapChain.extent.width;
    const u32 gh = ctx.swapChain.extent.height;
    if (gw == 0 || gh == 0)
    {
        return;
    }

    ctx.gbuffer.a = createRenderTarget(gw, gh, render_target_type::COLOR, g_framesInFlight);
    ctx.gbuffer.b = createRenderTarget(gw, gh, render_target_type::COLOR, g_framesInFlight);
    ctx.gbuffer.c = createRenderTarget(gw, gh, render_target_type::COLOR, g_framesInFlight);
    ctx.gbuffer.depth = createRenderTarget(gw, gh, render_target_type::DEPTH, g_framesInFlight);
}

void vk_dynamic_rhi::execute(const window_context_handle& ctx_handle, u32 frameIndex, const gpu_command_buffer& cmd, image_capture* capture)
{
    if (!ctx_handle.is_valid() || ctx_handle.as_index() >= _contexts.size()) {
        if (capture)
        {
            throw std::runtime_error("Vulkan screenshot: invalid window context");
        }
        return;
    }

    vk_window_context& ctx = _contexts[ctx_handle.as_index()];

    VkCommandBuffer cmdBuffer = beginFrame(ctx, frameIndex);
    if (cmdBuffer == VK_NULL_HANDLE)
    {
        if (capture)
        {
            throw std::runtime_error("Vulkan screenshot: swapchain went out of date");
        }
        return;
    }

    frame_readback readback;
    if (capture)
    {
        prepareFrameCapture(ctx, *capture, readback);
    }

    recordCommands(ctx, frameIndex % g_framesInFlight, cmdBuffer, cmd);
    if (capture)
    {
        recordFrameCapture(ctx, cmdBuffer, *capture, readback);
    }

    submitFrame(ctx, frameIndex, cmdBuffer);
    if (capture)
    {
        completeFrameCapture(frameIndex, readback, *capture);
    }
    presentFrame(ctx);
}

void vk_dynamic_rhi::waitForFrame(u32 frameIndex)
{
    const u32 currentFrame = frameIndex % g_framesInFlight;
    if (vkWaitForFences(_deviceHandle, 1, &frameSync[currentFrame].fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS)
    {
        throw std::runtime_error("Vulkan frame fence wait failed");
    }
}

VkCommandBuffer vk_dynamic_rhi::beginFrame(vk_window_context& ctx, u32 frameIndex)
{
    const u32 currentFrame = frameIndex % g_framesInFlight;

    waitForFrame(frameIndex);

    if (!ctx.acquire_image(frameIndex))
    {
        return VK_NULL_HANDLE;
    }

    VkCommandBuffer& cmdBuffer = _commandbuffer_pool.getCommandBuffer(currentFrame);
    if (vkResetCommandBuffer(cmdBuffer, 0) != VK_SUCCESS)
    {
        throw std::runtime_error("Vulkan command buffer reset failed");
    }

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = 0;
    beginInfo.pInheritanceInfo = nullptr;

    if (vkBeginCommandBuffer(cmdBuffer, &beginInfo) != VK_SUCCESS) {
        throw std::runtime_error("failed to begin recording command buffer!");
    }

    return cmdBuffer;
}

void vk_dynamic_rhi::recordCommands(const vk_window_context& ctx, u32 currentFrame, VkCommandBuffer cmdBuffer, const gpu_command_buffer& cmd)
{
    for (const gpu_command_base& command : cmd)
    {
        const u8* data = reinterpret_cast<const u8*>(&command);
        const gpu_command_base* gpu_cmd = &command;
        switch (gpu_cmd->type)
        {
            case gpu_command_type::RENDER_PASS_BEGIN:
                {
                    const auto* rb_cmd = reinterpret_cast<const gpu_render_pass_begin_command*>(data);

                    VkRenderPassBeginInfo renderPassInfo{};
                    renderPassInfo.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
                    auto found = std::find_if(_renderPasses.begin(), _renderPasses.end(), [passName = rb_cmd->pass](const vk_render_pass& pass) {
                        return passName == pass.name;
                    });
                    assert(found != _renderPasses.end());
                    renderPassInfo.renderPass = found->renderPass;

                    renderPassInfo.renderArea.offset = { 0, 0 };
                    renderPassInfo.renderArea.extent = { rb_cmd->width, rb_cmd->height };
                    
                    std::vector<VkClearValue> clearValues;

                    assert(rb_cmd->colorTargetCount <= g_maxMrtColorTargets);
                    for (u8 c = 0; c < rb_cmd->colorTargetCount; ++c)
                    {
                        clearValues.emplace_back().color = {{0.0f, 0.0f, 0.0f, 1.0f}};
                    }
                    if (rb_cmd->depthTargetCount > 0)
                    {
                        assert(rb_cmd->depthTargetCount == 1);
                        clearValues.emplace_back().depthStencil = {1.0f, 0};
                    }

                    vk_framebuffer_key fb_key{};
                    fb_key.pass = rb_cmd->pass;
                    fb_key.colorCount = rb_cmd->colorTargetCount;
                    for (u8 c = 0; c < rb_cmd->colorTargetCount; ++c)
                    {
                        fb_key.colorTargets[c] = rb_cmd->colorTargets[c];
                    }
                    fb_key.depthTarget = rb_cmd->depthTargetCount > 0 ? rb_cmd->depthTarget : render_target_handle{};
                    fb_key.width = rb_cmd->width;
                    fb_key.height = rb_cmd->height;

                    const vk_framebuffer& fb = findOrCreateFramebuffer(fb_key);

                    u32 fb_index = currentFrame;
                    if (rb_cmd->colorTargetCount > 0)
                    {
                        auto& rt = _renderTargets[rb_cmd->colorTargets[0].as_index()];
                        fb_index = rt.bFromSwapChain ? ctx.currentImageIndex : currentFrame;
                    }
                    else if (rb_cmd->depthTargetCount > 0)
                    {
                        auto& rt = _renderTargets[rb_cmd->depthTarget.as_index()];
                        fb_index = rt.bFromSwapChain ? ctx.currentImageIndex : currentFrame;
                    }

                    assert(fb.frameBuffers.size() > fb_index);
                    renderPassInfo.framebuffer = fb.frameBuffers[fb_index];

                    renderPassInfo.clearValueCount = static_cast<uint32_t>(clearValues.size());
                    renderPassInfo.pClearValues = clearValues.data();

                    vkCmdBeginRenderPass(cmdBuffer, &renderPassInfo, VK_SUBPASS_CONTENTS_INLINE);

                    const size_t passIndex = static_cast<size_t>(rb_cmd->pass);
                    assert(passIndex < kRenderPassPipelineLayoutCount);
                    _activePassPipelineLayout = _passPipelineLayouts[passIndex].get();
                }
                break;
            case gpu_command_type::RENDER_PASS_END:
                {
                    vkCmdEndRenderPass(cmdBuffer);
                    _activePassPipelineLayout = VK_NULL_HANDLE;
                }
                break;
            case gpu_command_type::SET_VIEWPORT:
                {
                    const auto* vp_cmd = reinterpret_cast<const gpu_set_viewport_command*>(data);
                    VkViewport viewport{};
                    viewport.x = float(vp_cmd->x);
                    viewport.y = float(vp_cmd->y + vp_cmd->height);
                    viewport.width = float(vp_cmd->width);
                    viewport.height = -float(vp_cmd->height); // Vulkan Flip Y
                    viewport.minDepth = 0.f;
                    viewport.maxDepth = 1.f;
                    vkCmdSetViewport(cmdBuffer, 0, 1, &viewport);
                }
                break;
            case gpu_command_type::SET_SCISSOR:
                {
                    const auto* sc_cmd = reinterpret_cast<const gpu_set_scissor_command*>(data);
                    VkRect2D scissor{};
                    scissor.offset = { sc_cmd->offset_x, sc_cmd->offset_y };
                    scissor.extent = { sc_cmd->extent_x, sc_cmd->extent_y };
                    vkCmdSetScissor(cmdBuffer, 0, 1, &scissor);
                }
                break;
            case gpu_command_type::BIND_PIPELINE:
                {
                    const auto* bp_cmd = reinterpret_cast<const gpu_bind_pipeline_command*>(data);
                    auto found = _pipelineStates.find(bp_cmd->pso_handle.get());
                    assert(found != _pipelineStates.end());
                    auto& pso = found->second;
                    vkCmdBindPipeline(cmdBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, pso.getPipeline());
                }
                break;
            case gpu_command_type::BIND_UNIFORM_BUFFER:
                {
                    const auto* bu_cmd = reinterpret_cast<const gpu_bind_uniform_buffer_command*>(data);
                    assert(_activePassPipelineLayout != VK_NULL_HANDLE);
                    auto& ub = _uniformBuffers[bu_cmd->ub_handle.as_index()];
                    vkCmdBindDescriptorSets(cmdBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, _activePassPipelineLayout, (u32)bu_cmd->position, 1, ub.getDescriptorSet(), 1, &bu_cmd->offset);
                }
                break;
            case gpu_command_type::BIND_TEXTURE:
                {
                    const auto* bt_cmd = reinterpret_cast<const gpu_bind_texture_command*>(data);
                    assert(_activePassPipelineLayout != VK_NULL_HANDLE);
                    auto found_tex = _textures.find(bt_cmd->tex_handle.get());
                    if (found_tex == _textures.end()) {
                        throw std::runtime_error("failed to bind texture! texture " + std::to_string(bt_cmd->tex_handle.get()) + " is not on the GPU!");
                    }
                    auto& tex = found_tex->second;
                    vkCmdBindDescriptorSets(cmdBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, _activePassPipelineLayout, (u32)bt_cmd->position, 1, &tex.descriptorSet, 0, nullptr);
                }
                break;
            case gpu_command_type::BIND_RENDER_TARGET:
                {
                    const auto* br_cmd = reinterpret_cast<const gpu_bind_render_target_command*>(data);
                    assert(_activePassPipelineLayout != VK_NULL_HANDLE);
                    auto rt_handle = br_cmd->rt_handle;
                    assert(rt_handle.is_valid());
                    auto& rt = _renderTargets[rt_handle.as_index()];
                    const u32 index = rt.bFromSwapChain ? ctx.currentImageIndex : currentFrame;

                    assert(rt.descriptorSets.size() > index);
                    VkDescriptorSet descriptorSet = rt.descriptorSets[index];

                    assert(descriptorSet);
                    vkCmdBindDescriptorSets(cmdBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, _activePassPipelineLayout, (u32)br_cmd->position, 1, &descriptorSet, 0, nullptr);
                }
                break;
            case gpu_command_type::BIND_SAMPLER:
                {
                    const auto* bs_cmd = reinterpret_cast<const gpu_bind_sampler_command*>(data);
                    assert(_activePassPipelineLayout != VK_NULL_HANDLE);
                    auto& smpl = _samplers[bs_cmd->smpl_handle.as_index()];
                    vkCmdBindDescriptorSets(cmdBuffer, VK_PIPELINE_BIND_POINT_GRAPHICS, _activePassPipelineLayout, (u32)bs_cmd->position, 1, &smpl.descriptorSet, 0, nullptr);
                }
                break;
            case gpu_command_type::BIND_DESCRIPTION_TABLE:
                {
                }
                break;
            case gpu_command_type::SET_BINDLESS:
                {
                    (void)reinterpret_cast<const gpu_set_bindless_command*>(data);
                    assert(_activePassPipelineLayout != VK_NULL_HANDLE);
                    VkDescriptorSet bindlessSetsHardcoded[] = {
                        _bindlessDescriptorSets[currentFrame],
                        _bindlessSamplerDescriptorSets[currentFrame],
                    };
                    vkCmdBindDescriptorSets(
                        cmdBuffer,
                        VK_PIPELINE_BIND_POINT_GRAPHICS,
                        _activePassPipelineLayout,
                        (u32)shader_binding::BINDLESS,
                        2,
                        bindlessSetsHardcoded,
                        0,
                        nullptr);
                }
                break;
            case gpu_command_type::BIND_VERTEX_BUFFER:
                {
                    const auto* bv_cmd = reinterpret_cast<const gpu_bind_vertex_command*>(data);
                    auto found = _meshes.find(bv_cmd->msh_handle.get());
                    assert(found != _meshes.end());
                    auto& gpuMesh = found->second;
                    VkBuffer vertexBuffers[] = { gpuMesh.vertexBuffer.get() };
                    VkDeviceSize offsets[] = { 0 };
                    vkCmdBindVertexBuffers(cmdBuffer, 0, 1, vertexBuffers, offsets);
                }
                break;
            case gpu_command_type::DRAW_INDEXED:
                {
                    const auto* di_cmd = reinterpret_cast<const gpu_draw_indexed_command*>(data);
                    auto found = _meshes.find(di_cmd->msh_handle.get());
                    assert(found != _meshes.end());
                    auto& gpuMesh = found->second;
                    vkCmdBindIndexBuffer(cmdBuffer, gpuMesh.indexBuffer.get(), 0, VK_INDEX_TYPE_UINT32);
                    vkCmdDrawIndexed(cmdBuffer, di_cmd->indexCount, 1, 0, 0, 0);
                }
                break;
            case gpu_command_type::DRAW_VERTEX:
                {
                    const auto* dv_cmd = reinterpret_cast<const gpu_draw_vertex_command*>(data);
                    vkCmdDraw(cmdBuffer, dv_cmd->vertexCount, 1, 0, 0);
                }
                break;
            case gpu_command_type::IMAGE_BARRIER:
                {
                    const auto* ti_cmd = reinterpret_cast<const gpu_image_barrier_command*>(data);
                    auto rt_handle = ti_cmd->rt_handle;
                    assert(rt_handle.is_valid());
                    auto& rt = _renderTargets[rt_handle.as_index()];

                    const u32 index = rt.bFromSwapChain ? ctx.currentImageIndex : currentFrame;
                    VkImage image = rt.images[index];
                    VkImageAspectFlags aspect = rt.desc.aspectFlags;

                    assert(rt.states.size() > index);

                    const resource_state trackedState = rt.states[index];
                    const auto src = utils::toVkBarrierState(trackedState);
                    const auto dst = utils::toVkBarrierState(ti_cmd->dst);

                    // acquire semaphore is waited at COLOR_ATTACHMENT_OUTPUT; the transition must be ordered after it
                    const bool waitsOnAcquire = rt.bFromSwapChain &&
                        (trackedState == resource_state::PRESENT || trackedState == resource_state::UNDEFINED);
                    const VkPipelineStageFlags srcStage = waitsOnAcquire
                        ? VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT
                        : src.stage;

                    VkImageMemoryBarrier barrier{};
                    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                    barrier.oldLayout = src.layout;
                    barrier.newLayout = dst.layout;
                    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                    barrier.image = image;
                    barrier.subresourceRange.aspectMask = aspect;
                    barrier.subresourceRange.baseMipLevel = 0;
                    barrier.subresourceRange.levelCount = 1;
                    barrier.subresourceRange.baseArrayLayer = 0;
                    barrier.subresourceRange.layerCount = 1;
                    barrier.srcAccessMask = src.access;
                    barrier.dstAccessMask = dst.access;

                    vkCmdPipelineBarrier(
                        cmdBuffer,
                        srcStage,
                        dst.stage,
                        0,
                        0, nullptr,
                        0, nullptr,
                        1, &barrier);

                    rt.states[index] = ti_cmd->dst;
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

void vk_dynamic_rhi::submitFrame(const vk_window_context& ctx, u32 frameIndex, VkCommandBuffer cmdBuffer)
{
    const u32 currentFrame = frameIndex % g_framesInFlight;

    if (vkEndCommandBuffer(cmdBuffer) != VK_SUCCESS) {
        throw std::runtime_error("failed to record command buffer!");
    }

	const VkPipelineStageFlags waitPipelineStage{ VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT };
	VkSubmitInfo submitInfo{
		.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO,
		.waitSemaphoreCount = 1,
		.pWaitSemaphores = &ctx.imageAvailableFor(frameIndex).handle,
		.pWaitDstStageMask = &waitPipelineStage,
		.commandBufferCount = 1,
		.pCommandBuffers = &cmdBuffer,
		.signalSemaphoreCount = 1,
		.pSignalSemaphores = &ctx.renderFinishedForCurrentImage().handle
	};
    
    if (vkResetFences(_deviceHandle, 1, &frameSync[currentFrame].fence) != VK_SUCCESS)
    {
        throw std::runtime_error("Vulkan frame fence reset failed");
    }
	if (vkQueueSubmit(_graphicsQueue, 1, &submitInfo, frameSync[currentFrame].fence) != VK_SUCCESS) {
		throw std::runtime_error("failed to submit draw command buffer!");
	}
}

void vk_dynamic_rhi::presentFrame(vk_window_context& ctx)
{
	VkPresentInfoKHR presentInfo{
        .sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR,
        .waitSemaphoreCount = 1,
        .pWaitSemaphores = &ctx.renderFinishedForCurrentImage().handle,
        .swapchainCount = 1,
        .pSwapchains = &ctx.swapChain.swapChain,
        .pImageIndices = &ctx.currentImageIndex,
        .pResults = nullptr
    };

    ctx.onPresentResult(vkQueuePresentKHR(_graphicsQueue, &presentInfo));
}

void vk_dynamic_rhi::prepareFrameCapture(const vk_window_context& ctx, image_capture& capture, frame_readback& readback)
{
    if (!(ctx.swapChain.imageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT))
    {
        throw std::runtime_error("Vulkan screenshot: surface does not support TRANSFER_SRC");
    }
    switch (ctx.swapChain.colorFormat)
    {
        case VK_FORMAT_R8G8B8A8_UNORM:
        case VK_FORMAT_R8G8B8A8_SRGB:
            break;
        case VK_FORMAT_B8G8R8A8_UNORM:
        case VK_FORMAT_B8G8R8A8_SRGB:
            readback.bgra = true;
            break;
        default:
            throw std::runtime_error("Vulkan screenshot: unsupported swapchain format " +
                std::to_string(ctx.swapChain.colorFormat));
    }
    capture = image_capture(ctx.swapChain.extent.width, ctx.swapChain.extent.height);
    readback.buffer.init(_deviceHandle, _device->getGPU(), capture.byte_size(), 1,
        VK_BUFFER_USAGE_TRANSFER_DST_BIT,
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, VK_NULL_HANDLE, VK_NULL_HANDLE);
    readback.buffer.map();
}

void vk_dynamic_rhi::recordFrameCapture(const vk_window_context& ctx, VkCommandBuffer cmdBuffer, const image_capture& capture, const frame_readback& readback)
{
    auto& target = _renderTargets[ctx.color_handle.as_index()];
    const u32 index = ctx.currentImageIndex;
    const auto source = utils::toVkBarrierState(target.states[index]);

    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = source.layout;
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barrier.srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = target.images[index];
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(cmdBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
        VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);

    VkBufferImageCopy region{};
    region.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    region.imageExtent = {capture.width, capture.height, 1};
    vkCmdCopyImageToBuffer(cmdBuffer, barrier.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
        readback.buffer.get(), 1, &region);

    barrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
    barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
    barrier.dstAccessMask = 0;
    vkCmdPipelineBarrier(cmdBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0, nullptr, 1, &barrier);
    target.states[index] = resource_state::PRESENT;

    VkBufferMemoryBarrier host_barrier{};
    host_barrier.sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
    host_barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    host_barrier.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    host_barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    host_barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    host_barrier.buffer = readback.buffer.get();
    host_barrier.size = VK_WHOLE_SIZE;
    vkCmdPipelineBarrier(cmdBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
        VK_PIPELINE_STAGE_HOST_BIT, 0, 0, nullptr, 1, &host_barrier, 0, nullptr);
}

void vk_dynamic_rhi::completeFrameCapture(u32 frameIndex, const frame_readback& readback, image_capture& capture)
{
    const u32 currentFrame = frameIndex % g_framesInFlight;

    if (vkWaitForFences(_deviceHandle, 1, &frameSync[currentFrame].fence, VK_TRUE, UINT64_MAX) != VK_SUCCESS)
    {
        throw std::runtime_error("Vulkan screenshot: failed to wait for readback");
    }
    capture.copy_pixels(readback.buffer.getMappedData(), capture.byte_size(),
        static_cast<size_t>(capture.width) * 4, readback.bgra);
}

void vk_dynamic_rhi::createCommandBufferPool()
{
    _commandbuffer_pool.init(_deviceHandle, _device->getQueueFamilyIndex(VK_QUEUE_GRAPHICS_BIT));
}

void vk_dynamic_rhi::createDescriptorPool()
{
    {
        VkDescriptorPoolSize poolSizes[] = {
            { VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, static_cast<uint32_t>(g_framesInFlight) * g_maxUniformBufferCount },
            { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, g_maxTexturesCount },
            { VK_DESCRIPTOR_TYPE_SAMPLER,       g_maxSamplersCount },
        };
    
        uint32_t totalCount = 0;
        for (auto& size : poolSizes) {
            totalCount += size.descriptorCount;
        }
    
        VkDescriptorPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        poolInfo.poolSizeCount = std::size(poolSizes);
        poolInfo.pPoolSizes = poolSizes;
        poolInfo.maxSets = totalCount;
        
        if (vkCreateDescriptorPool(_deviceHandle, &poolInfo, nullptr, &_descriptorPool) != VK_SUCCESS) {
            throw std::runtime_error("failed to create descriptor pool!");
        }
    }
    
    {
        VkDescriptorPoolSize poolSizes[] = {
            { VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, g_maxTexturesCount * g_framesInFlight },
            { VK_DESCRIPTOR_TYPE_SAMPLER, g_maxSamplersCount * g_framesInFlight },
        };
    
        VkDescriptorPoolCreateInfo poolInfo{};
        poolInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO;
        poolInfo.poolSizeCount = std::size(poolSizes);
        poolInfo.pPoolSizes = poolSizes;
        poolInfo.maxSets = g_framesInFlight * 2;
        poolInfo.flags = VK_DESCRIPTOR_POOL_CREATE_UPDATE_AFTER_BIND_BIT;
        
        if (vkCreateDescriptorPool(_deviceHandle, &poolInfo, nullptr, &_bindlessDescriptorPool) != VK_SUCCESS) {
            throw std::runtime_error("failed to create bindless descriptor pool!");
        }
    }

    std::printf("Descriptor pools created successfully\n");
}

void vk_dynamic_rhi::createDescriptorSetLayouts()
{
    _descriptors.emplace_back().init(_deviceHandle, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, shader_binding_stage::FRAGMENT);
    _descriptors.emplace_back().init(_deviceHandle, VK_DESCRIPTOR_TYPE_SAMPLER, shader_binding_stage::FRAGMENT);
    _descriptors.emplace_back().init(_deviceHandle, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, shader_binding_stage::VERTEX);
    _descriptors.emplace_back().init(_deviceHandle, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, shader_binding_stage::FRAGMENT);
    _descriptors.emplace_back().init(_deviceHandle, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, shader_binding_stage::BOTH);
    _descriptors.emplace_back().init(_deviceHandle, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, shader_binding_stage::VERTEX);
    _descriptors.emplace_back().init(_deviceHandle, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, shader_binding_stage::FRAGMENT);
    _descriptors.emplace_back().init(_deviceHandle, VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, shader_binding_stage::BOTH);
    _descriptors.emplace_back().init(_deviceHandle, VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, shader_binding_stage::FRAGMENT, true);
    _descriptors.emplace_back().init(_deviceHandle, VK_DESCRIPTOR_TYPE_SAMPLER, shader_binding_stage::FRAGMENT, true);
}

void vk_dynamic_rhi::createPassPipelineLayouts()
{
    auto bufferDSLVertex = findDescriptor(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, shader_binding_stage::VERTEX);
    assert(bufferDSLVertex != VK_NULL_HANDLE);

    auto bufferDSLBoth = findDescriptor(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, shader_binding_stage::BOTH);
    assert(bufferDSLBoth != VK_NULL_HANDLE);

    auto textureDSL = findDescriptor(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, shader_binding_stage::FRAGMENT);
    assert(textureDSL != VK_NULL_HANDLE);

    auto samplerDSL = findDescriptor(VK_DESCRIPTOR_TYPE_SAMPLER, shader_binding_stage::FRAGMENT);
    assert(samplerDSL != VK_NULL_HANDLE);

    auto bindlessTextureDSL = findDescriptor(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, shader_binding_stage::FRAGMENT, true);
    assert(bindlessTextureDSL != VK_NULL_HANDLE);
    auto bindlessSamplerDSL = findDescriptor(VK_DESCRIPTOR_TYPE_SAMPLER, shader_binding_stage::FRAGMENT, true);
    assert(bindlessSamplerDSL != VK_NULL_HANDLE);

    const std::vector<VkDescriptorSetLayout> baseLayouts = {
        bufferDSLBoth,
        bufferDSLBoth,
        bufferDSLBoth,
        bufferDSLBoth,
        textureDSL,
        textureDSL,
        samplerDSL,
        samplerDSL,
        bindlessTextureDSL,
        bindlessSamplerDSL,
    };

    std::vector<VkDescriptorSetLayout> deferredLayouts = baseLayouts;
    deferredLayouts.push_back(textureDSL);
    deferredLayouts.push_back(textureDSL);
    deferredLayouts.push_back(textureDSL);
    deferredLayouts.push_back(textureDSL);
    deferredLayouts.push_back(samplerDSL);

    _passPipelineLayouts[static_cast<size_t>(render_pass_name::SHADOW_PASS)].init(_deviceHandle, baseLayouts);
    _passPipelineLayouts[static_cast<size_t>(render_pass_name::FORWARD_PASS)].init(_deviceHandle, baseLayouts);
    _passPipelineLayouts[static_cast<size_t>(render_pass_name::GBUFFER_PASS)].init(_deviceHandle, baseLayouts);
    _passPipelineLayouts[static_cast<size_t>(render_pass_name::DEFERRED_LIGHTING_PASS)].init(_deviceHandle, deferredLayouts);
}

void vk_dynamic_rhi::createBindlessDescriptorSets()
{
    auto bindlessImageLayout = findDescriptor(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, shader_binding_stage::FRAGMENT, true);
    assert(bindlessImageLayout != VK_NULL_HANDLE);
    auto bindlessSamplerLayout = findDescriptor(VK_DESCRIPTOR_TYPE_SAMPLER, shader_binding_stage::FRAGMENT, true);
    assert(bindlessSamplerLayout != VK_NULL_HANDLE);

    for (u32 i = 0; i < g_framesInFlight; i++)
    {
        u32 sampledImageVarCount = g_maxTexturesCount;
        VkDescriptorSetVariableDescriptorCountAllocateInfo varImg{};
        varImg.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO;
        varImg.descriptorSetCount = 1;
        varImg.pDescriptorCounts = &sampledImageVarCount;

        VkDescriptorSetAllocateInfo allocInfoImg{};
        allocInfoImg.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocInfoImg.pNext = &varImg;
        allocInfoImg.descriptorPool = _bindlessDescriptorPool;
        allocInfoImg.descriptorSetCount = 1;
        allocInfoImg.pSetLayouts = &bindlessImageLayout;

        if (vkAllocateDescriptorSets(_deviceHandle, &allocInfoImg, &_bindlessDescriptorSets[i]) != VK_SUCCESS) {
            throw std::runtime_error("failed to allocate bindless descriptor set!");
        }

        u32 samplerVarCount = g_maxSamplersCount;
        VkDescriptorSetVariableDescriptorCountAllocateInfo varSmpl{};
        varSmpl.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO;
        varSmpl.descriptorSetCount = 1;
        varSmpl.pDescriptorCounts = &samplerVarCount;

        VkDescriptorSetAllocateInfo allocInfoSmpl{};
        allocInfoSmpl.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocInfoSmpl.pNext = &varSmpl;
        allocInfoSmpl.descriptorPool = _bindlessDescriptorPool;
        allocInfoSmpl.descriptorSetCount = 1;
        allocInfoSmpl.pSetLayouts = &bindlessSamplerLayout;

        if (vkAllocateDescriptorSets(_deviceHandle, &allocInfoSmpl, &_bindlessSamplerDescriptorSets[i]) != VK_SUCCESS) {
            throw std::runtime_error("failed to allocate bindless sampler descriptor set!");
        }
    }
}

pipeline_state_handle vk_dynamic_rhi::createPSO(const pipeline_state_desc& desc)
{
    const render_pass_name passName = desc.pass;

    pipeline_state_handle pso_handle(static_cast<u32>(_pipelineStates.size() + 1));

    {
        auto pair = _pipelineStates.emplace(pso_handle.get(), _deviceHandle);
        assert(pair.second);

        vk_pipeline_state& pso = pair.first->second;

        vk_pipeline_state_desc init_desc;

        auto found = std::find_if(_renderPasses.begin(), _renderPasses.end(), [passName](const vk_render_pass& pass) {
            return passName == pass.name;
        });
        assert(found != _renderPasses.end());
        init_desc.renderPass = found->renderPass;
        u32 colorCount = 1;
        if (passName == render_pass_name::SHADOW_PASS) colorCount = 0;
        else if (passName == render_pass_name::GBUFFER_PASS) colorCount = 3;
        init_desc.colorAttachmentsCount = colorCount;

        init_desc.pipelineLayout = _passPipelineLayouts[static_cast<size_t>(passName)].get();

        if (desc.useVertexIndexBuffers)
        {
            init_desc.bindingDesc = VkVertexInputBindingDescription {
                .binding = 0,
                .stride = sizeof(vertex),
                .inputRate = VK_VERTEX_INPUT_RATE_VERTEX,
            };

            init_desc.attributes.emplace_back() = VkVertexInputAttributeDescription{
                .location = (u32)init_desc.attributes.size(),
                .binding = 0,
                .format = VK_FORMAT_R32G32B32_SFLOAT,
                .offset = offsetof(vertex, position),
            };

            init_desc.attributes.emplace_back() = VkVertexInputAttributeDescription{
                .location = (u32)init_desc.attributes.size(),
                .binding = 0,
                .format = VK_FORMAT_R32G32B32_SFLOAT,
                .offset = offsetof(vertex, normal),
            };

            init_desc.attributes.emplace_back() = VkVertexInputAttributeDescription{
                .location = (u32)init_desc.attributes.size(),
                .binding = 0,
                .format = VK_FORMAT_R32G32_SFLOAT,
                .offset = offsetof(vertex, texCoords),
            };

            init_desc.attributes.emplace_back() = VkVertexInputAttributeDescription{
                .location = (u32)init_desc.attributes.size(),
                .binding = 0,
                .format = VK_FORMAT_R32G32B32_SFLOAT,
                .offset = offsetof(vertex, color),
            };
        }

        pso.init(desc.shaderName, init_desc);

        std::printf("PSO %u created successfully\n", pso_handle.get());
    }

    return pso_handle;
}

render_target_handle vk_dynamic_rhi::createRenderTarget(u32 width, u32 height, render_target_type rt_type, u32 count, bool skip_resources)
{
    auto& rt = _renderTargets.emplace_back();
    render_target_handle rt_handle(static_cast<u32>(_renderTargets.size()));

    auto textureDSL = findDescriptor(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, shader_binding_stage::FRAGMENT);
    const bool bIsColor = rt_type == render_target_type::COLOR;
    vk_render_target_desc init_desc {
        .count = count,
        .format = bIsColor ? colorFormat : depthFormat,
        .extent = VkExtent2D{width, height},
        .usage = bIsColor
            ? VkImageUsageFlags(VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT)
            : VkImageUsageFlags(VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT),
        .properties = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
        .aspectFlags = bIsColor ? VK_IMAGE_ASPECT_COLOR_BIT : VK_IMAGE_ASPECT_DEPTH_BIT,
        .bUseDescriptorSet = true,
        .descriptorPool = _descriptorPool,
        .descriptorSetLayout = textureDSL
    };

    rt.init(_deviceHandle, _device->getGPU(), init_desc);

    if (!skip_resources)
    {
        rt.createResources();
    }

    std::printf("Render Target %u created successfully\n", rt_handle.get());

    return rt_handle;
}

mesh_handle vk_dynamic_rhi::createMesh(mesh* msh)
{
    assert(msh != nullptr);
    u32 meshHash = msh->getHash();

    auto it = _meshes.find(meshHash);
    if (it != _meshes.end()) {
        return mesh_handle(it->first);
    }

    auto pair = _meshes.emplace(meshHash, vk_mesh());
    assert(pair.second);

    vk_mesh& vkmsh = pair.first->second;
    vkmsh.init(_deviceHandle, _device->getGPU(), msh);

    std::printf("Mesh %u created successfully\n", meshHash);

    return mesh_handle(meshHash);
}

sampler_handle vk_dynamic_rhi::createSampler(const sampler_desc& desc, resource_binding_mode binding_mode)
{
    auto samplerDSL = findDescriptor(VK_DESCRIPTOR_TYPE_SAMPLER, shader_binding_stage::FRAGMENT);
    assert(samplerDSL != VK_NULL_HANDLE);

    vk_sampler& vksmpl = _samplers.emplace_back();
    vksmpl.init(_deviceHandle, samplerDSL, _descriptorPool, desc);

    sampler_handle smpl_handle(static_cast<u32>(_samplers.size()));
    if (binding_mode == resource_binding_mode::BINDLESS && _bindlessSamplerDescriptorSets[0] != VK_NULL_HANDLE)
    {
        writeSamplerToBindlessSlot0(vksmpl.sampler);
    }

    std::printf("Sampler %d created successfully\n", smpl_handle.get());

    return smpl_handle;
}
            
texture_handle vk_dynamic_rhi::createTexture(texture* tex)
{
    assert(tex);

    texture_handle tex_handle(tex->getHash());
    auto it = _textures.find(tex_handle.get());
    if (it != _textures.end()) {
        return tex_handle;
    }

    auto pair = _textures.emplace(tex_handle.get(), vk_texture());
    assert(pair.second);

    auto textureDSL = findDescriptor(VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, shader_binding_stage::FRAGMENT);
    assert(textureDSL != VK_NULL_HANDLE);

    vk_texture& vktex = pair.first->second;
    vktex.init(tex, _deviceHandle, _device->getGPU(), textureDSL, _descriptorPool);

    if (tex->getResourceBindingMode() == resource_binding_mode::BINDLESS)
    {
        assert(_nextBindlessTextureSlot < g_maxTexturesCount);
        vktex.bindlessSlot = _nextBindlessTextureSlot++;
        tex->setBindlessTextureSlot(vktex.bindlessSlot);
    }
    else
    {
        vktex.bindlessSlot = std::numeric_limits<u32>::max();
        tex->setBindlessTextureSlot(std::numeric_limits<u32>::max());
    }
    
    std::printf("Texture %u created successfully\n", tex_handle.get());

    return tex_handle;
}

void vk_dynamic_rhi::loadTextureToGPU(const texture_handle& tex_handle, u32 frameIndex)
{
    auto it = _textures.find(tex_handle.get());
    if (it == _textures.end()) {
        return;
    }

    auto& vktex = it->second;

    transitionImageLayout(vktex.texImage, VK_FORMAT_R8G8B8A8_SRGB, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL);
    copyBufferToImage(vktex.stgBuffer, vktex.texImage, vktex.texExtent.width, vktex.texExtent.height);
    transitionImageLayout(vktex.texImage, VK_FORMAT_R8G8B8A8_SRGB, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);

    vktex.free_staging();

    if (vktex.bindlessSlot != std::numeric_limits<u32>::max())
    {
        writeTextureToAllBindlessDescriptorFrames(vktex);
    }

    std::printf("Texture %u uploaded successfully\n", tex_handle.get());
}

uniform_buffer_handle vk_dynamic_rhi::createUniformBuffer(size_t bufferSize, u32 count, shader_binding_stage stage)
{
    auto bufferDSL = findDescriptor(VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC, stage);
    assert(bufferDSL != VK_NULL_HANDLE);

    vk_buffer& buffer = _uniformBuffers.emplace_back();
    buffer.init(_deviceHandle, _device->getGPU(), getAlignedUniformBufferSize(bufferSize), count, VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT, bufferDSL, _descriptorPool);
    buffer.map();

    uniform_buffer_handle ub_handle(static_cast<u32>(_uniformBuffers.size()));
    std::printf("Uniform buffer %d created successfully\n", ub_handle.get());

    return ub_handle;
}

uniform_buffer_allocation vk_dynamic_rhi::getUniformBufferMemory(const uniform_buffer_handle& ub_handle, size_t alignedSize, size_t offset)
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

void vk_dynamic_rhi::waitIdle()
{
    vkDeviceWaitIdle(_deviceHandle);
}

VkCommandBuffer vk_dynamic_rhi::beginSingleTimeCommands()
{
    VkCommandBufferAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    allocInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocInfo.commandPool = _commandbuffer_pool.get();
    allocInfo.commandBufferCount = 1;

    VkCommandBuffer commandBuffer;
    vkAllocateCommandBuffers(_deviceHandle, &allocInfo, &commandBuffer);

    VkCommandBufferBeginInfo beginInfo{};
    beginInfo.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;

    vkBeginCommandBuffer(commandBuffer, &beginInfo);

    return commandBuffer;
}

void vk_dynamic_rhi::endSingleTimeCommands(VkCommandBuffer commandBuffer)
{
    vkEndCommandBuffer(commandBuffer);

    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.commandBufferCount = 1;
    submitInfo.pCommandBuffers = &commandBuffer;

    vkQueueSubmit(_graphicsQueue, 1, &submitInfo, VK_NULL_HANDLE);
    vkQueueWaitIdle(_graphicsQueue);

    vkFreeCommandBuffers(_deviceHandle, _commandbuffer_pool.get(), 1, &commandBuffer);
}

void vk_dynamic_rhi::copyBuffer(VkBuffer srcBuffer, VkBuffer dstBuffer, VkDeviceSize size)
{
    VkCommandBuffer commandBuffer = beginSingleTimeCommands();

    VkBufferCopy copyRegion{};
    copyRegion.size = size;
    vkCmdCopyBuffer(commandBuffer, srcBuffer, dstBuffer, 1, &copyRegion);

    endSingleTimeCommands(commandBuffer);
}

void vk_dynamic_rhi::transitionImageLayout(VkImage image, VkFormat format, VkImageLayout oldLayout, VkImageLayout newLayout)
{
    VkCommandBuffer commandBuffer = beginSingleTimeCommands();

    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.oldLayout = oldLayout;
    barrier.newLayout = newLayout;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    barrier.subresourceRange.baseMipLevel = 0;
    barrier.subresourceRange.levelCount = 1;
    barrier.subresourceRange.baseArrayLayer = 0;
    barrier.subresourceRange.layerCount = 1;
    barrier.srcAccessMask = 0; // TODO
    barrier.dstAccessMask = 0; // TODO

    VkPipelineStageFlags sourceStage;
    VkPipelineStageFlags destinationStage;

    if (oldLayout == VK_IMAGE_LAYOUT_UNDEFINED && newLayout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
        barrier.srcAccessMask = 0;
        barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;

        sourceStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
        destinationStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    } else if (oldLayout == VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL && newLayout == VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL) {
        barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;

        sourceStage = VK_PIPELINE_STAGE_TRANSFER_BIT;
        destinationStage = VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
    } else {
        throw std::invalid_argument("unsupported layout transition!");
    }

    vkCmdPipelineBarrier(
        commandBuffer,
        sourceStage,
        destinationStage,
        0,
        0, nullptr,
        0, nullptr,
        1, &barrier
    );

    endSingleTimeCommands(commandBuffer);
}

void vk_dynamic_rhi::copyBufferToImage(VkBuffer buffer, VkImage image, uint32_t width, uint32_t height)
{
    VkCommandBuffer commandBuffer = beginSingleTimeCommands();

    VkBufferImageCopy region{};
    region.bufferOffset = 0;
    region.bufferRowLength = 0;
    region.bufferImageHeight = 0;

    region.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    region.imageSubresource.mipLevel = 0;
    region.imageSubresource.baseArrayLayer = 0;
    region.imageSubresource.layerCount = 1;

    region.imageOffset = {0, 0, 0};
    region.imageExtent = {
        width,
        height,
        1
    };

    vkCmdCopyBufferToImage(
        commandBuffer,
        buffer,
        image,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
        1,
        &region
    );

    endSingleTimeCommands(commandBuffer);
}

void vk_dynamic_rhi::writeSamplerToBindlessSlot0(VkSampler vkSampler) const
{
    for (u32 f = 0; f < g_framesInFlight; ++f)
    {
        VkDescriptorImageInfo samplerInfo{};
        samplerInfo.sampler = vkSampler;

        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = _bindlessSamplerDescriptorSets[f];
        write.dstBinding = 0;
        write.dstArrayElement = 0;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        write.pImageInfo = &samplerInfo;

        vkUpdateDescriptorSets(_deviceHandle, 1, &write, 0, nullptr);
    }
}

void vk_dynamic_rhi::writeTextureToAllBindlessDescriptorFrames(const vk_texture& vktex) const
{
    if (vktex.bindlessSlot == std::numeric_limits<u32>::max())
    {
        return;
    }

    VkDescriptorImageInfo imageInfo{};
    imageInfo.imageLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    imageInfo.imageView = vktex.texImageView;

    for (u32 f = 0; f < g_framesInFlight; ++f)
    {
        VkWriteDescriptorSet write{};
        write.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        write.dstSet = _bindlessDescriptorSets[f];
        write.dstBinding = 0;
        write.dstArrayElement = vktex.bindlessSlot;
        write.descriptorCount = 1;
        write.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
        write.pImageInfo = &imageInfo;

        vkUpdateDescriptorSets(_deviceHandle, 1, &write, 0, nullptr);
    }
}

VkDescriptorSetLayout vk_dynamic_rhi::findDescriptor(VkDescriptorType in_type, shader_binding_stage in_stage, bool in_bindless) const
{
    auto it = std::find_if(_descriptors.begin(), _descriptors.end(), [in_type, in_stage, in_bindless](const vk_descriptor& desc)
    {
        return desc.type == in_type && desc.stage == in_stage && desc.bindless == in_bindless;
    });
    if (it != _descriptors.end())
    {
        return it->descriptorSetLayout;
    }
    return VK_NULL_HANDLE;
}

const vk_framebuffer& vk_dynamic_rhi::findOrCreateFramebuffer(const vk_framebuffer_key &key)
{
    u64 h = key.hash();
    auto it = _framebuffers.find(h);
    if (it != _framebuffers.end())
        return it->second;

    auto found = std::find_if(_renderPasses.begin(), _renderPasses.end(), [passName = key.pass](const vk_render_pass& pass) {
        return passName == pass.name;
    });
    assert(found != _renderPasses.end());

    u32 count = 0;
    for (u8 c = 0; c < key.colorCount; ++c)
    {
        auto& rt = _renderTargets[key.colorTargets[c].as_index()];
        if (count == 0)
        {
            count = rt.desc.count;
        }
        else
        {
            assert(count == rt.desc.count);
        }
    }
    if (key.depthTarget.is_valid())
    {
        auto& rt = _renderTargets[key.depthTarget.as_index()];
        if (count == 0)
        {
            count = rt.desc.count;
        }
        else
        {
            assert(count == rt.desc.count);
        }
    }

    VkExtent2D extent{ key.width, key.height };
    vk_framebuffer_desc fb_desc
    {
        .count = count,
        .extent = extent,
        .renderPass = found->renderPass,
    };

    fb_desc.viewsPerFrame.resize(count);
    for (u32 slot = 0; slot < count; ++slot)
    {
        for (u8 c = 0; c < key.colorCount; ++c)
        {
            auto& rt = _renderTargets[key.colorTargets[c].as_index()];
            fb_desc.viewsPerFrame[slot].push_back(rt.views[slot]);
        }
        if (key.depthTarget.is_valid())
        {
            auto& rt = _renderTargets[key.depthTarget.as_index()];
            fb_desc.viewsPerFrame[slot].push_back(rt.views[slot]);
        }
    }

    auto pair = _framebuffers.emplace(h, vk_framebuffer());
    assert(pair.second);

    vk_framebuffer& fb = pair.first->second;
    fb.key = key;
    fb.init(_deviceHandle, _device->getGPU(), fb_desc);

    return fb;
}
