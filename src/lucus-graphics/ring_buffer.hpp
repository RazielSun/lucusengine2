#pragma once

#include "pch.hpp"

#include "render_types.hpp"

namespace lucus
{
    class dynamic_rhi;

    class ring_buffer
    {
    public:
        ring_buffer(const std::shared_ptr<dynamic_rhi>& rhi) : _rhi(rhi) { init(); }
        ~ring_buffer() = default;

        void beginFrame(u32 frameIndex);
        void endFrame();

        uniform_buffer_allocation allocate(size_t size);

    protected:
        void init();

    private:
        std::shared_ptr<dynamic_rhi> _rhi;

        uniform_buffer_handle _handle;

        size_t _step {0};
        u32 _count {0};
        size_t _totalSize {0};

        u32 _currentFrameIndex { 0 };
        u64 _head { 0 };
        u64 _tail { 0 };

        struct ring_buffer_frame
        {
            u32 frameIndex { 0 };
            u64 end { 0 };
        };
        
        std::deque<ring_buffer_frame> _frames;
    };
}