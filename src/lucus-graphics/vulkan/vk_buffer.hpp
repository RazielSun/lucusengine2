#pragma once

#include "vk_pch.hpp"

#include "render_types.hpp"

namespace lucus
{
    class vk_buffer
    {
        public:
            void init(VkDevice device, VkPhysicalDevice gpu, VkDeviceSize size, u32 count, VkBufferUsageFlags usage, VkMemoryPropertyFlags properties, VkDescriptorSetLayout descriptorSetLayout, VkDescriptorPool descriptorPool);
            void cleanup();

            void map();
            void unmap();
            void write(const void* data, size_t size, size_t offset = 0);

            VkBuffer get() const { return _buffer; }
            VkDeviceMemory getMemory() const { return _memory; }
            u8* getMappedData() const { return static_cast<u8*>(_mapped); }

            VkDeviceSize getSize() const { return _slotSize * _count; }
            VkDeviceSize getSlotSize() const { return _slotSize; }
            
            VkDescriptorSet* getDescriptorSet() { return &_descriptorSet; }

        private:
            VkDevice _device{ VK_NULL_HANDLE };
            VkPhysicalDevice _gpu{ VK_NULL_HANDLE };

            VkBuffer _buffer{ VK_NULL_HANDLE };
            VkDeviceMemory _memory{ VK_NULL_HANDLE };
            void* _mapped{ nullptr };
            VkDeviceSize _slotSize{ 0 };
            u32 _count{ 1 }; // Number of elements in the buffer (for dynamic uniform buffers)

            VkDescriptorSetLayout _descriptorSetLayout{ VK_NULL_HANDLE };
            VkDescriptorPool _descriptorPool{ VK_NULL_HANDLE };
            VkDescriptorSet _descriptorSet{ VK_NULL_HANDLE }; // We use DYNAMIC with one descriptor set
    };
}