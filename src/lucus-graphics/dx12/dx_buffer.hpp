#pragma once

#include "dx_pch.hpp"

#include "render_types.hpp"

namespace lucus
{
    class dx_buffer
    {
        public:
            void init(Com<ID3D12Device> device, size_t bufferSize, u32 count);
            void cleanup();

            void write(const void* data, size_t size, size_t offset = 0);

            Com<ID3D12Resource> get() const { return _buffer; }
            void* getMemory() const { return _mapped; }
            u8* getMappedData() const { return static_cast<u8*>(_mapped); }

            size_t getSize() const { return _slotSize * _count; }
            size_t getSlotSize() const { return _slotSize; }

        private:
            Com<ID3D12Device> _device;
            Com<ID3D12Resource> _buffer;

            void* _mapped{ nullptr };

            size_t _slotSize{ 0 };
            u32 _count{ 1 }; // Number of elements in the buffer (for dynamic uniform buffers)
    };
}
