// SPDX-License-Identifier: GPL-2.0-or-later

#include <celrender/compute.h>

namespace celestia::gl
{

#if defined(GL_COMPUTE_SHADER) && !defined(__EMSCRIPTEN__)
namespace
{
using Access = gpu::ComputeBufferBinding::Access;

unsigned int limit(GLenum name)
{
    GLint value;
    glGetIntegerv(name, &value);
    return static_cast<unsigned int>(value);
}

class Pipeline final : public gpu::ComputePipeline
{
public:
    Pipeline(const Device& device, const gpu::ComputePipelineDescriptor& desc) :
        ComputePipeline(desc), owner(device) {}

    ~Pipeline() override
    {
        if (program)
            glDeleteProgram(program);
    }

    bool init(std::string_view source)
    {
        for (GLuint i = 0; i < 3; ++i)
        {
            GLint count;
            glGetIntegeri_v(GL_MAX_COMPUTE_WORK_GROUP_COUNT, i, &count);
            maxGroups[i] = static_cast<unsigned int>(count);
        }
        uniformAlignment = owner.uniformBufferOffsetAlignment();
        storageAlignment = owner.storageBufferOffsetAlignment();
        maxUniformSize = limit(GL_MAX_UNIFORM_BLOCK_SIZE);
        if (storageAlignment)
            maxStorageSize = limit(GL_MAX_SHADER_STORAGE_BLOCK_SIZE);
        for (const auto& binding : buffers)
        {
            bool uniform = binding.access == Access::Uniform;
            if (binding.minSize > (uniform ? maxUniformSize : maxStorageSize) ||
                binding.slot >= limit(uniform ? GL_MAX_UNIFORM_BUFFER_BINDINGS : GL_MAX_SHADER_STORAGE_BUFFER_BINDINGS))
                return false;
        }
        for (const auto& input : textures)
            if (input.texture >= limit(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS))
                return false;
        if (output.specified() && output.index() >= limit(GL_MAX_IMAGE_UNITS))
            return false;

#ifdef GL_ES
        std::string code = "#version 310 es\nprecision highp float;\nprecision highp int;\n";
#else
        std::string code = "#version 430\n";
        if (!checkVersion(GL_4_3))
        {
            code = "#version 420\n#extension GL_ARB_compute_shader : require\n";
            if (storageAlignment)
                code += "#extension GL_ARB_shader_storage_buffer_object : require\n";
        }
#endif
        program = createComputeProgram(code.append(source));
        if (!program)
            return false;

        GLint count;
        glGetProgramiv(program, GL_ACTIVE_UNIFORM_BLOCKS, &count);
        for (GLint i = 0; i < count; ++i)
        {
            GLint slot, size;
            glGetActiveUniformBlockiv(program, i, GL_UNIFORM_BLOCK_BINDING, &slot);
            glGetActiveUniformBlockiv(program, i, GL_UNIFORM_BLOCK_DATA_SIZE, &size);
            if (!hasBlock(slot, size, true))
                return false;
        }
        if (storageAlignment)
        {
            glGetProgramInterfaceiv(program, GL_SHADER_STORAGE_BLOCK, GL_ACTIVE_RESOURCES, &count);
            constexpr GLenum properties[]{ GL_BUFFER_BINDING, GL_BUFFER_DATA_SIZE };
            for (GLint i = 0; i < count; ++i)
            {
                GLint values[2];
                glGetProgramResourceiv(program, GL_SHADER_STORAGE_BLOCK, i, 2, properties, 2, nullptr, values);
                if (!hasBlock(values[0], values[1], false))
                    return false;
            }
        }
        return true;
    }

    bool hasBlock(GLint slot, GLint size, bool uniform) const
    {
        return std::any_of(buffers.begin(), buffers.end(), [&](const auto& binding)
        {
            return binding.slot == static_cast<GLuint>(slot) && (binding.access == Access::Uniform) == uniform &&
                   binding.minSize >= static_cast<std::size_t>(size);
        });
    }

    bool dispatch(const gpu::ComputeDispatch& work) const
    {
        if (!accepts(work))
            return false;
        for (const auto& range : work.buffers)
        {
            auto* buffer = dynamic_cast<const Buffer*>(&range.buffer);
            if (!buffer || !buffer->id() || (buffer->type() == gpu::Buffer::Type::Vertex && !buffer->storage()) ||
                range.offset > buffer->size() || range.size > buffer->size() - range.offset)
                return false;
        }
        for (const auto& input : work.textures)
        {
            if (input.data)
            {
                const auto* data = dynamic_cast<const DataTexture*>(input.data);
                if (!data || !data->filterable())
                    return false;
                continue;
            }
            if (!dynamic_cast<const SamplerState*>(input.sampler))
                return false;
            if (input.meter ? !input.meter->binding().belongsTo(targetOperations())
                            : !dynamic_cast<const SampledTexture*>(input.texture))
                return false;
        }
        const auto* image = dynamic_cast<const DataTexture*>(work.output);
        if (work.output && (!image || !image->storageImage()))
            return false;

        GLint previous;
        glGetIntegerv(GL_CURRENT_PROGRAM, &previous);
        if (previous)
        {
            GLint deleted;
            glGetProgramiv(previous, GL_DELETE_STATUS, &deleted);
            if (deleted)
                previous = 0;
        }
        glUseProgram(program);
        GLbitfield before = 0;
        GLbitfield after = 0;
        for (std::size_t i = 0; i < buffers.size(); ++i)
        {
            const auto& range = work.buffers[i];
            const auto& binding = buffers[i];
            auto target = binding.access == Access::Uniform ? GL_UNIFORM_BUFFER : GL_SHADER_STORAGE_BUFFER;
            glBindBufferRange(target, binding.slot, static_cast<const Buffer&>(range.buffer).id(),
                              static_cast<GLintptr>(range.offset), static_cast<GLsizeiptr>(range.size));
            if (binding.access == Access::ReadWrite)
            {
                before |= GL_SHADER_STORAGE_BARRIER_BIT;
                after |= GL_SHADER_STORAGE_BARRIER_BIT | GL_VERTEX_ATTRIB_ARRAY_BARRIER_BIT | GL_BUFFER_UPDATE_BARRIER_BIT;
            }
        }
        for (std::size_t i = 0; i < textures.size(); ++i)
        {
            const auto& input = work.textures[i];
            auto unit = textures[i].texture;
            glBindSampler(unit, input.data ? 0 : static_cast<const SamplerState*>(input.sampler)->id);
            if (input.data)
                input.data->bind(unit);
            else if (input.meter)
                input.meter->bindMeter(unit);
            else
                input.texture->bind(unit);
        }
        if (image)
        {
            glBindImageTexture(output.index(), image->storageImage(), 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
            before |= GL_SHADER_IMAGE_ACCESS_BARRIER_BIT;
            after |= GL_TEXTURE_FETCH_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT;
        }
        // Order earlier reads before overwrites, then publish writes to later consumers.
        if (before)
            glMemoryBarrier(before);
        glDispatchCompute(work.groups[0], work.groups[1], work.groups[2]);
        if (after)
            glMemoryBarrier(after);

        if (image)
            glBindImageTexture(output.index(), 0, 0, GL_FALSE, 0, GL_WRITE_ONLY, GL_RGBA16F);
        for (const auto& input : textures)
        {
            glBindSampler(input.texture, 0);
            gpu::TextureSlot(input.texture).clear2D();
        }
        if (!textures.empty())
            gpu::TextureSlot::restoreDefault();
        for (const auto& binding : buffers)
            glBindBufferBase(binding.access == Access::Uniform ? GL_UNIFORM_BUFFER : GL_SHADER_STORAGE_BUFFER,
                             binding.slot, 0);
        glUseProgram(previous);
        return true;
    }

    const Device& owner;
    GLuint program{};
};
} // namespace

bool Device::supportsCompute() const noexcept
{
#ifdef GL_ES
    return checkVersion(GLES_3_1);
#else
    return checkVersion(GL_4_3) || (checkVersion(GL_4_2) && ARB_compute_shader);
#endif
}

std::size_t Device::storageBufferOffsetAlignment() const noexcept
{
    if (!supportsCompute())
        return 0;
#ifndef GL_ES
    if (!checkVersion(GL_4_3) && !ARB_shader_storage_buffer_object)
        return 0;
#endif
    return limit(GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT);
}

std::unique_ptr<gpu::ComputePipeline> Device::createComputePipeline(const gpu::ComputePipelineDescriptor& desc)
{
    if (!supportsCompute() || !desc.valid())
        return nullptr;
    auto pipeline = std::make_unique<Pipeline>(*this, desc);
    if (!pipeline->init(desc.source))
        return nullptr;
    return pipeline;
}

static bool dispatchCompute(const Device& device, const gpu::ComputePipeline& pipeline, const gpu::ComputeDispatch& work)
{
    auto* native = dynamic_cast<const Pipeline*>(&pipeline);
    return native && &native->owner == &device && native->dispatch(work);
}
#else
bool Device::supportsCompute() const noexcept { return false; }
std::size_t Device::storageBufferOffsetAlignment() const noexcept { return 0; }
std::unique_ptr<gpu::ComputePipeline> Device::createComputePipeline(const gpu::ComputePipelineDescriptor&) { return nullptr; }
static bool dispatchCompute(const Device&, const gpu::ComputePipeline&, const gpu::ComputeDispatch&) { return false; }
#endif

gpu::Buffer::SharedPtr Device::createStorageBuffer(std::size_t size)
{
    if (!size || size % 4 || !storageBufferOffsetAlignment())
        return {};
    auto buffer = createCheckedBuffer(gpu::Buffer::Type::Vertex, size, gpu::Buffer::Usage::Dynamic);
    if (buffer)
        static_cast<Buffer&>(*buffer).m_storage = true;
    return buffer;
}

std::unique_ptr<gpu::DataTexture> Device::createStorageTexture(int width, int height, gpu::Sampler sampler)
{
    if (!supportsCompute())
        return nullptr;
    return DataTexture::create(gpu::DataTexture::Format::RGBA16F, width, height, sampler, {}, true);
}

} // namespace celestia::gl
