#include "ring_buffer.hpp"

#include "dynamic_rhi.hpp"

using namespace lucus;

void ring_buffer::init()
{
    assert(_rhi != nullptr);

    _step = _rhi->getAlignedUniformBufferSize(sizeof(frame_uniform_buffer));
    _count = g_maxUniformBufferCount * (g_framesInFlight + 1);
    _totalSize = _step * _count;

    _handle = _rhi->createUniformBuffer(_step, _count, shader_binding_stage::BOTH);
}

void ring_buffer::beginFrame(u32 frameIndex)
{
    while (!_frames.empty() && frameIndex - _frames.front().frameIndex >= g_framesInFlight)
    {
        _tail = _frames.front().end;
        _frames.pop_front();
    }
    _currentFrameIndex = frameIndex;
}

void ring_buffer::endFrame()
{
    _frames.push_back({ _currentFrameIndex, _head });
}

uniform_buffer_allocation ring_buffer::allocate(size_t size)
{
    const size_t alignedSize = _rhi->getAlignedUniformBufferSize(size);
    assert(alignedSize <= _step && "Allocation size exceeds the step size of the ring buffer.");

    u64 start = _head;
    const u64 physical = start % _totalSize;
    if (physical + _step > _totalSize)
    {
        start += _totalSize - physical;
    }

    if (start + _step - _tail > _totalSize)
    {
        throw std::runtime_error("ring_buffer: out of space, GPU still reading older frames");
    }

    _head = start + alignedSize;
    return _rhi->getUniformBufferMemory(_handle, alignedSize, start % _totalSize);
}