#include "m_buffer.hpp"

using namespace lucus;

void m_buffer::init(id<MTLDevice> device, size_t size, u32 count, shader_binding_stage in_stage)
{
    assert(device);

    _slotSize = size;
    _count = count;
    _stage = in_stage;

    _buffer = [device newBufferWithLength:getSize() options:MTLResourceStorageModeShared];

    if (!_buffer)
    {
        throw std::runtime_error("Failed to create Metal buffer");
    }
}

void m_buffer::write(const void* data, size_t size, size_t offset)
{
    assert(_buffer);
    assert(data);
    assert(size + offset <= _buffer.length);

    void* bufferPointer = _buffer.contents;
    if (!bufferPointer)
    {
        throw std::runtime_error("Failed to get buffer contents pointer");
    }

    std::memcpy((u8*)bufferPointer + offset, data, size);
}

void* m_buffer::getMemory() const
{
    void* mapped = _buffer.contents;
    if (!mapped)
    {
        throw std::runtime_error("Failed to get buffer contents pointer");
    }
    return mapped;
}

void m_buffer::cleanup()
{
    _buffer = nil;
}