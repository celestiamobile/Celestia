// SPDX-License-Identifier: GPL-2.0-or-later

#include <celrender/capabilities.h>
#include <celrender/gl/rendertarget.h>

namespace celestia::gpu
{

namespace
{
thread_local std::optional<bool> linearOverride;
}

ScopedLinearRendering::ScopedLinearRendering(bool enabled) noexcept : previous(linearOverride)
{
    linearOverride = enabled;
}
ScopedLinearRendering::~ScopedLinearRendering() { linearOverride = previous; }
bool sRGBRendering() noexcept { return linearOverride ? *linearOverride : gl::sRGBRendering; }
void setSRGBRendering(bool enabled) noexcept { gl::sRGBRendering = enabled; }
bool colorBufferHalfFloat() noexcept { return gl::colorBufferHalfFloat; }
bool dualSourceBlending() noexcept { return gl::dualSourceBlending; }
bool supportsWireframe() noexcept { return !gl::IsEmbedded; }
int maxPointSize() noexcept { return gl::maxPointSize; }
float maxLineWidth() noexcept { return gl::maxLineWidth; }

unsigned int maxSamples() noexcept
{
    GLint samples = 1;
    glGetIntegerv(GL_MAX_SAMPLES, &samples);
    return samples > 0 ? static_cast<unsigned int>(samples) : 1u;
}

bool hasError() { return glGetError() != GL_NO_ERROR; }

void clearErrors()
{
    while (hasError())
    {
    }
}

#ifdef DEPTH_STATE_DEBUG
void logDepthState()
{
    GLfloat clear, range[2];
    glGetFloatv(GL_DEPTH_CLEAR_VALUE, &clear);
    glGetFloatv(GL_DEPTH_RANGE, range);
    GLfloat bias, scale;
    glGetFloatv(GL_POLYGON_OFFSET_UNITS, &bias);
    glGetFloatv(GL_POLYGON_OFFSET_FACTOR, &scale);
    fmt::print("Depth offset: {} bits: {} clear: {} range: {} - {} slope: {}\n",
               bias, gl::targetOperations().current().depthBitsWhileBound(), clear, range[0], range[1], scale);
}
#endif

bool getInfo(std::map<std::string, std::string>& info)
{
    info["API"] = "OpenGL";

    const char* s;
    s = reinterpret_cast<const char*>(glGetString(GL_VERSION));
    if (s != nullptr)
        info["APIVersion"] = s;

    s = reinterpret_cast<const char*>(glGetString(GL_VENDOR));
    if (s != nullptr)
        info["Vendor"] = s;

    s = reinterpret_cast<const char*>(glGetString(GL_RENDERER));
    if (s != nullptr)
        info["Renderer"] = s;

    s = reinterpret_cast<const char*>(glGetString(GL_SHADING_LANGUAGE_VERSION));
    if (s != nullptr)
    {
        info["Language"] = "GLSL";
        info["LanguageVersion"] = s;
    }

    GLint redBits = 0;
    GLint greenBits = 0;
    GLint blueBits = 0;
    GLint alphaBits = 0;
    GLint depthBits = 0;
#ifdef GL_ES
    // GLES 3.0 still supports GL_*_BITS queries.
    glGetIntegerv(GL_RED_BITS, &redBits);
    glGetIntegerv(GL_GREEN_BITS, &greenBits);
    glGetIntegerv(GL_BLUE_BITS, &blueBits);
    glGetIntegerv(GL_ALPHA_BITS, &alphaBits);
    glGetIntegerv(GL_DEPTH_BITS, &depthBits);
#else
    // GL 3.2 Core removed GL_*_BITS; query the bound draw framebuffer's
    // attachments. The attachment names differ for the default FB vs a user
    // FBO (Qt's QOpenGLWidget renders into its own FBO).
    GLint drawFbo = 0;
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &drawFbo);
    const GLenum colorAttach = (drawFbo == 0) ? GL_BACK_LEFT : GL_COLOR_ATTACHMENT0;
    const GLenum depthAttach = (drawFbo == 0) ? GL_DEPTH     : GL_DEPTH_ATTACHMENT;
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, colorAttach,
                                          GL_FRAMEBUFFER_ATTACHMENT_RED_SIZE, &redBits);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, colorAttach,
                                          GL_FRAMEBUFFER_ATTACHMENT_GREEN_SIZE, &greenBits);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, colorAttach,
                                          GL_FRAMEBUFFER_ATTACHMENT_BLUE_SIZE, &blueBits);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, colorAttach,
                                          GL_FRAMEBUFFER_ATTACHMENT_ALPHA_SIZE, &alphaBits);
    glGetFramebufferAttachmentParameteriv(GL_DRAW_FRAMEBUFFER, depthAttach,
                                          GL_FRAMEBUFFER_ATTACHMENT_DEPTH_SIZE, &depthBits);
#endif

    if (alphaBits == 0)
        info["ColorComponent"] = fmt::format("RGB{}{}{}", redBits, greenBits, blueBits);
    else
        info["ColorComponent"] = fmt::format("RGBA{}{}{}{}", redBits, greenBits, blueBits, alphaBits);

    info["DepthComponent"] = std::to_string(depthBits);

    GLint maxTextureSize = 0;
    glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTextureSize);
    info["MaxTextureSize"] = std::to_string(maxTextureSize);

    GLint maxTextureUnits = 1;
    glGetIntegerv(GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS, &maxTextureUnits);
    info["MaxTextureUnits"] = std::to_string(maxTextureUnits);

    // GL 3.2 Core removed antialiased point/line queries; GL_POINT_SIZE_RANGE /
    // GL_LINE_WIDTH_RANGE are core. GLES 3.0 only exposes the ALIASED variants.
    std::array<GLint, 2> pointSizeRange = { 0, 0 };
    std::array<GLfloat, 2> lineWidthRange = { 0.0f, 0.0f };
#ifdef GL_ES
    glGetIntegerv(GL_ALIASED_POINT_SIZE_RANGE, pointSizeRange.data());
    glGetFloatv(GL_ALIASED_LINE_WIDTH_RANGE, lineWidthRange.data());
#else
    glGetIntegerv(GL_POINT_SIZE_RANGE, pointSizeRange.data());
    glGetFloatv(GL_LINE_WIDTH_RANGE, lineWidthRange.data());
#endif
    info["PointSizeMin"] = std::to_string(pointSizeRange[0]);
    info["PointSizeMax"] = std::to_string(pointSizeRange[1]);
    info["LineWidthMin"] = std::to_string(lineWidthRange[0]);
    info["LineWidthMax"] = std::to_string(lineWidthRange[1]);

#ifndef GL_ES
    // GL_MAX_VARYING_FLOATS / GL_MAX_VARYING_COMPONENTS are unreliable on
    // some Core drivers (Apple's GL 4.1 Metal returns 0); use the per-stage
    // vertex output limit which is the canonical 3.2+ Core query.
    GLint maxVaryings = 0;
    glGetIntegerv(GL_MAX_VERTEX_OUTPUT_COMPONENTS, &maxVaryings);
    info["MaxVaryingFloats"] = std::to_string(maxVaryings);
#endif

    if (gl::EXT_texture_filter_anisotropic)
    {
        float maxAnisotropy = 0.0f;
        glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &maxAnisotropy);
        info["MaxAnisotropy"] = fmt::format("{:.2f}", maxAnisotropy);
    }

    // GL 3.2 Core / GLES 3.0: glGetString(GL_EXTENSIONS) is removed; iterate
    // GL_NUM_EXTENSIONS + glGetStringi.
    GLint numExtensions = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &numExtensions);
    std::string extensions;
    extensions.reserve(static_cast<std::size_t>(numExtensions) * 32);
    for (GLint i = 0; i < numExtensions; ++i)
    {
        const char* ext = reinterpret_cast<const char*>(glGetStringi(GL_EXTENSIONS, static_cast<GLuint>(i)));
        if (ext == nullptr)
            continue;
        if (!extensions.empty())
            extensions.push_back(' ');
        extensions.append(ext);
    }
    if (!extensions.empty())
        info["Extensions"] = std::move(extensions);

    return true;
}

} // namespace celestia::gpu
