#include "dx_buffer.hpp"

using namespace lucus;

void dx_buffer::init(Com<ID3D12Device> device, size_t bufferSize, u32 count)
{
    _device = device;
    _slotSize = bufferSize;
    _count = count;

    CD3DX12_HEAP_PROPERTIES heapProps(D3D12_HEAP_TYPE_UPLOAD);
    CD3DX12_RESOURCE_DESC bufferDesc = CD3DX12_RESOURCE_DESC::Buffer(getSize());

    ThrowIfFailed(device->CreateCommittedResource(
            &heapProps,
            D3D12_HEAP_FLAG_NONE,
            &bufferDesc,
            D3D12_RESOURCE_STATE_GENERIC_READ,
            nullptr,
            IID_PPV_ARGS(&_buffer)), "Failed to create buffer");

    ThrowIfFailed(_buffer->Map(0, nullptr, reinterpret_cast<void**>(&_mapped)), "Failed to map buffer");
}

void dx_buffer::cleanup()
{
    if (_buffer) {
        _buffer->Unmap(0, nullptr);
        _buffer.Reset();
    }
    _mapped = nullptr;
}

void dx_buffer::write(const void* data, size_t size, size_t offset)
{
    assert(data);
    assert(size + offset <= getSize());
    if (!_mapped) {
        throw std::runtime_error("Buffer is not mapped");
    }
    memcpy(getMappedData() + offset, data, size);
}