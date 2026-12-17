#include "vk_buffer.hpp"

#include "vk_utils.hpp"

using namespace lucus;

void vk_buffer::init(VkDevice device, VkPhysicalDevice gpu, VkDeviceSize size, u32 count, VkBufferUsageFlags usage, VkMemoryPropertyFlags properties, VkDescriptorSetLayout descriptorSetLayout, VkDescriptorPool descriptorPool)
{
    _device = device;
    _gpu = gpu;
    _slotSize = size;
    _count = count;

    utils::createBuffer(_device, _gpu, getSize(), usage, properties, _buffer, _memory);

    _descriptorSetLayout = descriptorSetLayout;
    _descriptorPool = descriptorPool;

    if (_descriptorSetLayout != VK_NULL_HANDLE && _descriptorPool != VK_NULL_HANDLE)
    {
        VkDescriptorSetAllocateInfo allocInfo{};
        allocInfo.sType = VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO;
        allocInfo.descriptorPool = _descriptorPool;
        allocInfo.descriptorSetCount = 1;
        allocInfo.pSetLayouts = &_descriptorSetLayout;

        if (vkAllocateDescriptorSets(_device, &allocInfo, &_descriptorSet) != VK_SUCCESS) {
            throw std::runtime_error("failed to allocate descriptor set!");
        }

        VkDescriptorBufferInfo bufferInfo{};
        bufferInfo.buffer = _buffer;
        bufferInfo.offset = 0;
        bufferInfo.range = getSlotSize(); // Use slot size for dynamic uniform buffers

        VkWriteDescriptorSet descriptorWrite{};
        descriptorWrite.sType = VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET;
        descriptorWrite.dstSet = _descriptorSet;
        descriptorWrite.dstBinding = 0; // Assuming binding 0 for the uniform buffer
        descriptorWrite.dstArrayElement = 0;
        descriptorWrite.descriptorType = VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC;
        descriptorWrite.descriptorCount = 1;
        descriptorWrite.pBufferInfo = &bufferInfo;

        vkUpdateDescriptorSets(_device, 1, &descriptorWrite, 0, nullptr);
    }
}

void vk_buffer::cleanup()
{
    if (_buffer != VK_NULL_HANDLE) {
        vkDestroyBuffer(_device, _buffer, nullptr);
        _buffer = VK_NULL_HANDLE;
    }
    if (_memory != VK_NULL_HANDLE) {
        vkFreeMemory(_device, _memory, nullptr);
        _memory = VK_NULL_HANDLE;
    }
}

void vk_buffer::map()
{
    if (vkMapMemory(_device, _memory, 0, getSize(), 0, &_mapped) != VK_SUCCESS) {
        throw std::runtime_error("failed to map buffer memory!");
    }
}

void vk_buffer::unmap()
{
    if (_mapped) {
        vkUnmapMemory(_device, _memory);
        _mapped = nullptr;
    }
}

void vk_buffer::write(const void* data, size_t size, size_t offset)
{
    if (!_mapped) {
        throw std::runtime_error("Buffer memory is not mapped!");
    }
    if (offset + size > getSize()) {
        throw std::out_of_range("Write range exceeds buffer size!");
    }
    std::memcpy(static_cast<char*>(_mapped) + offset, data, size);
}