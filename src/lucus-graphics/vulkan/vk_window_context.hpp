#pragma once

#include "vk_pch.hpp"

#include "vk_render_types.hpp"
#include "vk_buffer.hpp"

namespace lucus
{
    class window;

    struct vk_swapchain
    {
        VkFormat colorFormat{};
        VkColorSpaceKHR colorSpace{};
        VkExtent2D extent{};

        uint32_t imageCount{ 0 };
        VkImageUsageFlags imageUsage{0};

        VkSwapchainKHR swapChain{ VK_NULL_HANDLE };

        void init(VkPhysicalDevice gpu, VkDevice device, VkSurfaceKHR surface, VkExtent2D framebufferExtent);
        void cleanup();

        private:
            VkDevice _device{ VK_NULL_HANDLE };
    };
    
    struct vk_window_context
    {
        VkSurfaceKHR surface{ VK_NULL_HANDLE };

        vk_swapchain swapChain;

        VkSurfaceFormatKHR selectedFormat;

        uint32_t currentImageIndex = 0;
        std::array<vk_semaphore, g_framesInFlight> imageAvailable{};
        std::vector<vk_semaphore> renderFinished{};

        VkExtent2D windowExtent{};
        bool bSwapchainStale{ false };

        render_target_handle color_handle;
        render_target_handle depth_handle;

        window_gbuffer_targets gbuffer{};

        void init(VkInstance instance, VkPhysicalDevice gpu, VkDevice device, window* window);
        void init_images(vk_render_target& render_target);
        void cleanup();

        VkExtent2D currentWindowExtent() const;
        bool needsSwapchainRecreation() const;
        void createSwapchain();

        bool acquire_image(u32 frameIndex);
        void onPresentResult(VkResult result);

        const vk_semaphore& imageAvailableFor(u32 frameIndex) const { return imageAvailable[frameIndex % g_framesInFlight]; }
        const vk_semaphore& renderFinishedForCurrentImage() const { return renderFinished[currentImageIndex]; }

    protected:
        void initSurface(VkPhysicalDevice gpu);

    private:
        VkInstance _instance{ VK_NULL_HANDLE };
        VkDevice _device{ VK_NULL_HANDLE };
        VkPhysicalDevice _gpu{ VK_NULL_HANDLE };
        window* _window{ nullptr };
    };
}
