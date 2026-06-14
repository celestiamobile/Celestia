#pragma once

#include <span>
#include <string>

#include <celrender/gl/profile.h>

#ifdef _WIN32
#ifdef IMPORT_GLSUPPORT
#define CELAPI __declspec(dllimport)
#else
#define CELAPI __declspec(dllexport)
#endif
#else
#define CELAPI
#endif
#include <epoxy/gl.h>

#ifdef GL_ES
#ifdef glDepthRange
#undef glDepthRange
#endif
#define glDepthRange glDepthRangef
#endif

namespace celestia::gl
{
enum Version
{
    GL_3     = 30,
    GL_3_0   = 30,
    GL_3_1   = 31,
    GL_3_2   = 32,
    GL_3_3   = 33,
    GL_4     = 40,
    GL_4_0   = 40,
    GL_4_1   = 41,
    GL_4_2   = 42,
    GL_4_3   = 43,
    GL_4_4   = 44,
    GL_4_5   = 45,
    GL_4_6   = 46,
    GLES_3   = 30,
    GLES_3_0 = 30,
    GLES_3_1 = 31,
    GLES_3_2 = 32,
};

inline constexpr Version RequiredVersion = IsEmbedded ? GLES_3_0 : GL_3_3;

#ifndef GL_ES
extern CELAPI bool ARB_invalidate_subdata; //NOSONAR
extern CELAPI bool ARB_texture_storage; //NOSONAR
extern CELAPI bool ARB_compute_shader; //NOSONAR
extern CELAPI bool ARB_shader_storage_buffer_object; //NOSONAR
#endif
extern CELAPI bool dualSourceBlending; //NOSONAR
extern CELAPI bool colorBufferHalfFloat; //NOSONAR
extern CELAPI bool ARB_texture_compression_bptc; //NOSONAR
extern CELAPI bool EXT_texture_compression_s3tc; //NOSONAR
extern CELAPI bool EXT_texture_compression_s3tc_srgb; //NOSONAR
extern CELAPI bool EXT_texture_filter_anisotropic; //NOSONAR
extern CELAPI bool EXT_texture_sRGB_R8; //NOSONAR
extern CELAPI bool MESA_pack_invert; //NOSONAR
#ifdef GL_ES
extern CELAPI bool OES_texture_border_clamp; //NOSONAR
#ifdef __APPLE__
#ifndef GL_VARIABLE_RASTERIZATION_RATE_ANGLE
#define GL_VARIABLE_RASTERIZATION_RATE_ANGLE 0x96BC
#endif
extern CELAPI bool supportsRasterizationRateMap;

class ScopedPhysicalRasterization
{
    bool active = supportsRasterizationRateMap && glIsEnabled(GL_VARIABLE_RASTERIZATION_RATE_ANGLE);

public:
    ScopedPhysicalRasterization()
    {
        if (active)
        {
            glFlush();
            glDisable(GL_VARIABLE_RASTERIZATION_RATE_ANGLE);
        }
    }

    ~ScopedPhysicalRasterization()
    {
        if (active)
        {
            glFlush();
            glEnable(GL_VARIABLE_RASTERIZATION_RATE_ANGLE);
        }
    }
};
#endif
extern CELAPI PFNGLTEXSTORAGE2DMULTISAMPLEPROC texStorage2DMultisampleANGLE; //NOSONAR
#endif
extern CELAPI GLint maxPointSize; //NOSONAR
extern CELAPI GLint maxTextureSize; //NOSONAR
extern CELAPI GLint maxDepthTextureSamples; //NOSONAR
extern CELAPI GLfloat maxLineWidth; //NOSONAR
extern CELAPI GLint maxTextureAnisotropy; //NOSONAR
// Set explicitly before starting resource workers on backends that emulate
// RGB8 or legacy L8/L8A8 with RGBA8 (ANGLE Metal and D3D11).
extern CELAPI bool expandRGB8ToRGBA8; //NOSONAR
extern CELAPI bool expandLuminanceToRGBA8; //NOSONAR

bool init(std::span<const std::string> = {}) noexcept;
bool checkVersion(int) noexcept;

} // end namespace celestia::gl
