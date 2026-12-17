#pragma once

#include "pch.hpp"

#include "core_types.hpp"
#include "render_types.hpp"

namespace lucus
{
    static constexpr u32 COMMAND_MAX_SIZE  = 256;
    static constexpr u32 COMMAND_ALIGNMENT = 16;

    static_assert(__STDCPP_DEFAULT_NEW_ALIGNMENT__ >= COMMAND_ALIGNMENT);

    constexpr u16 commandStride(size_t size)
    {
        return static_cast<u16>((size + COMMAND_ALIGNMENT - 1) & ~size_t(COMMAND_ALIGNMENT - 1));
    }

    enum class gpu_command_type : u16
    {
        UNDEFINED = 0,
        RENDER_PASS_BEGIN,
        RENDER_PASS_END,
        SET_VIEWPORT,
        SET_SCISSOR,
        IMAGE_BARRIER,
        BIND_PIPELINE,
        BIND_UNIFORM_BUFFER,
        BIND_TEXTURE,
        BIND_RENDER_TARGET,
        BIND_SAMPLER,
        BIND_DESCRIPTION_TABLE,
        SET_BINDLESS,
        BIND_VERTEX_BUFFER,
        DRAW_INDEXED,
        DRAW_VERTEX,
    };

    struct gpu_command_base
    {
        gpu_command_type type;
        u16 size { 0 };

        explicit gpu_command_base(gpu_command_type in_type) : type(in_type) {}
    };

    class gpu_command_iterator
    {
    public:
        explicit gpu_command_iterator(const u8* ptr) : _ptr(ptr) {}

        const gpu_command_base& operator*() const
        {
            const auto& command = *reinterpret_cast<const gpu_command_base*>(_ptr);
            assert(command.type != gpu_command_type::UNDEFINED);
            assert(command.size != 0);
            return command;
        }

        gpu_command_iterator& operator++()
        {
            _ptr += (**this).size;
            return *this;
        }

        bool operator!=(const gpu_command_iterator& other) const { return _ptr != other._ptr; }

    private:
        const u8* _ptr;
    };

    struct gpu_command_buffer
    {
        std::vector<u8> data;

        template<class T, class... Args>
        T& emplaceCommand(Args&&... args)
        {
            static_assert(std::is_base_of_v<gpu_command_base, T>);
            static_assert(std::is_trivially_copyable_v<T>);
            static_assert(sizeof(T) <= COMMAND_MAX_SIZE);
            static_assert(alignof(T) <= COMMAND_ALIGNMENT);

            constexpr u16 stride = commandStride(sizeof(T));

            const size_t offset = data.size();
            data.resize(offset + stride);

            u8* dst = data.data() + offset;
            std::memset(dst, 0, stride);

            T* command = new (dst) T(std::forward<Args>(args)...);
            command->size = stride;
            return *command;
        }

        gpu_command_iterator begin() const { return gpu_command_iterator(data.data()); }
        gpu_command_iterator end() const { return gpu_command_iterator(data.data() + data.size()); }
    };

    struct gpu_render_pass_begin_command : public gpu_command_base
    {
        gpu_render_pass_begin_command(render_pass_name in_pass, u8 in_color, u8 in_depth, u32 _width, u32 _height)
        : gpu_command_base(gpu_command_type::RENDER_PASS_BEGIN)
        , pass(in_pass)
        , colorTargetCount(in_color)
        , depthTargetCount(in_depth)
        , width(_width)
        , height(_height)
        {}

        render_pass_name pass;
        u8 colorTargetCount;
        u8 depthTargetCount;
        u8 _pad;

        u32 width;
        u32 height;

        render_target_handle colorTargets[g_maxMrtColorTargets];
        render_target_handle depthTarget;
    };

    struct gpu_render_pass_end_command : public gpu_command_base
    {
        gpu_render_pass_end_command()
        : gpu_command_base(gpu_command_type::RENDER_PASS_END)
        {}
    };

    struct gpu_image_barrier_command : public gpu_command_base
    {
        gpu_image_barrier_command(const render_target_handle& _rt_handle, resource_state _src, resource_state _dst, image_barrier_aspect _aspect, u8 _slot)
        : gpu_command_base(gpu_command_type::IMAGE_BARRIER)
        , rt_handle(_rt_handle)
        , src(_src)
        , dst(_dst)
        , aspect(_aspect)
        , slot(_slot)
        {}

        render_target_handle rt_handle;
        resource_state src;
        resource_state dst;
        image_barrier_aspect aspect;
        u8 slot{0};
    };

    struct gpu_set_viewport_command : public gpu_command_base
    {
        gpu_set_viewport_command(u32 _x, u32 _y, u32 _width, u32 _height)
        : gpu_command_base(gpu_command_type::SET_VIEWPORT)
        , x(_x)
        , y(_y)
        , width(_width)
        , height(_height)
        {}

        u32 x;
        u32 y;
        u32 width;
        u32 height;
    };

    struct gpu_set_scissor_command : public gpu_command_base
    {
        gpu_set_scissor_command(i32 _ox, i32 _oy, u32 _ex, u32 _ey)
        : gpu_command_base(gpu_command_type::SET_SCISSOR)
        , offset_x(_ox)
        , offset_y(_oy)
        , extent_x(_ex)
        , extent_y(_ey)
        {}

        i32 offset_x;
        i32 offset_y;
        u32 extent_x;
        u32 extent_y;
    };

    struct gpu_bind_pipeline_command : public gpu_command_base
    {
        gpu_bind_pipeline_command(pipeline_state_handle _pso_handle) : gpu_command_base(gpu_command_type::BIND_PIPELINE), pso_handle(_pso_handle) {}

        pipeline_state_handle pso_handle;
    };

    struct gpu_bind_uniform_buffer_command : public gpu_command_base
    {
        gpu_bind_uniform_buffer_command(uniform_buffer_handle _ub_handle, u32 _offset, u8 _position)
            : gpu_command_base(gpu_command_type::BIND_UNIFORM_BUFFER)
            , ub_handle(_ub_handle)
            , offset(_offset)
            , position(_position)
        {}

        uniform_buffer_handle ub_handle;
        u32 offset{0};
        u8 position{0};
    };

    struct gpu_bind_texture_command : public gpu_command_base
    {
        gpu_bind_texture_command(texture_handle _tex_handle, u8 _position)
            : gpu_command_base(gpu_command_type::BIND_TEXTURE)
            , tex_handle(_tex_handle)
            , position(_position)
        {}

        texture_handle tex_handle;
        u8 position{0};
        u8 _pad[3]{};
    };

    struct gpu_bind_render_target_command : public gpu_command_base
    {
        gpu_bind_render_target_command(render_target_handle _rt_handle, render_target_type _type, u8 _position, u8 _slot)
            : gpu_command_base(gpu_command_type::BIND_RENDER_TARGET)
            , rt_handle(_rt_handle)
            , type(_type)
            , position(_position)
            , slot(_slot)
        {}

        render_target_handle rt_handle;
        render_target_type type;
        u8 position{0};
        u8 slot{0};
        u8 _pad[2]{};
    };

    struct gpu_bind_sampler_command : public gpu_command_base
    {
        gpu_bind_sampler_command(sampler_handle _smpl_handle, u8 _position)
            : gpu_command_base(gpu_command_type::BIND_SAMPLER)
            , smpl_handle(_smpl_handle)
            , position(_position)
        {}

        sampler_handle smpl_handle;
        u8 position{0};
        u8 _pad[3]{};
    };

    struct gpu_bind_description_table_command : public gpu_command_base
    {
        gpu_bind_description_table_command(render_pass_name in_pass) : gpu_command_base(gpu_command_type::BIND_DESCRIPTION_TABLE), pass(in_pass) {}

        render_pass_name pass;
    };

    struct gpu_set_bindless_command : public gpu_command_base
    {
        gpu_set_bindless_command(u32 _srvDescriptorIndex = 0, u32 _samplerDescriptorIndex = 0)
            : gpu_command_base(gpu_command_type::SET_BINDLESS)
            , srvDescriptorIndex(_srvDescriptorIndex)
            , samplerDescriptorIndex(_samplerDescriptorIndex)
        {}

        u32 srvDescriptorIndex{0};
        u32 samplerDescriptorIndex{0};
    };

    struct gpu_bind_vertex_command : public gpu_command_base
    {
        gpu_bind_vertex_command(mesh_handle _msh_handle, u8 _position) : gpu_command_base(gpu_command_type::BIND_VERTEX_BUFFER), msh_handle(_msh_handle), position(_position) {}

        mesh_handle msh_handle;
        u8 position{0};
    };

    struct gpu_draw_vertex_command : public gpu_command_base
    {
        gpu_draw_vertex_command(u32 count) : gpu_command_base(gpu_command_type::DRAW_VERTEX), vertexCount(count) {}

        u32 vertexCount = 0;
    };

    struct gpu_draw_indexed_command : public gpu_command_base
    {
        gpu_draw_indexed_command(mesh_handle _msh_handle, u32 count) : gpu_command_base(gpu_command_type::DRAW_INDEXED), msh_handle(_msh_handle), indexCount(count) {}

        mesh_handle msh_handle;
        u32 indexCount = 0;
    };
}