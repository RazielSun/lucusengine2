#pragma once

#include "m_pch.hpp"

#include "core_types.hpp"
#include "render_types.hpp"

namespace lucus
{
    class m_buffer
    {
        public:
            void init(id<MTLDevice> device, size_t size, u32 count, shader_binding_stage in_stage = shader_binding_stage::VERTEX);
            void cleanup();

            void write(const void* data, size_t size, size_t offset = 0);

            id<MTLBuffer> get() const { return _buffer; }
            void* getMemory() const;
            u8* getMappedData() const{ return static_cast<u8*>(getMemory()); }

            size_t getSize() const { return _slotSize * _count; }
            size_t getSlotSize() const { return _slotSize; }

            shader_binding_stage getStage() const { return _stage; }

        private:
            id<MTLBuffer> _buffer{ nil };

            size_t _slotSize{ 0 };
            u32 _count{ 1 }; // Number of elements in the buffer (for dynamic uniform buffers)
            shader_binding_stage _stage{ shader_binding_stage::VERTEX };
    };
}