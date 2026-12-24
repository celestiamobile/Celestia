// Copyright (C) 2026-present, the Celestia Development Team
// SPDX-License-Identifier: GPL-2.0-or-later

#include "terrainshadows.h"

#include <algorithm>
#include <cmath>

#include <Eigen/Geometry>

#include "render.h"
#include "shadermanager.h"
#include "terrainlod.h"

namespace celestia::engine
{
namespace
{
constexpr float Magnification = 6.0f;
// Units 7-12 and 14-15 can all be occupied by terrain, scattering and eclipses.
constexpr int WideUnit = 13;
constexpr int DetailUnit = 16;
}

bool
TerrainShadows::prepare(Renderer& renderer, const Eigen::Vector3f& sun, const Eigen::Vector3f& forward,
                        const Eigen::Vector3f& axes, const Eigen::Vector3f& eye, float low, float high,
                        float pixWidth, const Observer* observer, const Surface* surface,
                        std::uint64_t frame, std::uint64_t previous)
{
    wide = renderer.getShadowFBO(0);
    if (!wide || !wide->isValid())
        return false;

    ShaderProperties props;
    props.texUsage = TexUsage::Terrain;
    props.fishEyeOverride = FisheyeOverrideMode::Disabled;
    depth = renderer.getShaderManager().getShader(props);
    if (!depth || !depth->isTerrain())
        return false;

    const auto size = wide->width();
    const float radius = axes.maxCoeff();
    const float disk = radius * (1.0f + std::abs(high)) * 1.25f;
    // Cover a 16 km square including its diagonal, except on small bodies.
    const float local = std::min(8.0f * std::sqrt(2.0f), radius * 0.1f);
    const float gap = (eye.norm() - 1.0f - low) * radius;
    const float extent = std::clamp(1.5f * gap, local, disk);
    // Once the whole disk fits, keep at most two shadow texels per screen
    // pixel by widening the projection, without reallocating the shared map.
    const float screenExtent = radius * size / (4.0f * pixWidth);
    // Fade the higher resolution and its smaller depth bias together.
    const float coverage = std::min(extent, screenExtent) / disk;
    detailWeight = std::clamp(5.0f * (1.0f - coverage), 0.0f, 1.0f);
    if (detailWeight > 0.0f || (detail && screenExtent < 1.1f * disk))
        lastDetail = frame;
    if (detailWeight > 0.0f && (!detail || detail->width() != size))
    {
        GLint read;
        glGetIntegerv(GL_READ_FRAMEBUFFER_BINDING, &read);
        glActiveTexture(GL_TEXTURE0 + DetailUnit);
        detail = std::make_unique<FramebufferObject>(size, size, FramebufferObject::Attachment::Depth);
        glActiveTexture(GL_TEXTURE0);
        glBindFramebuffer(GL_READ_FRAMEBUFFER, read);
    }

    // Keep a local, body-fixed grid per view. Snapping relative to the planet
    // center moves the sample lattice by many texels as the Sun turns.
    std::erase_if(anchors, [=](const Anchor& a) { return a.frame != frame && a.frame != previous; });
    auto it = std::find_if(anchors.begin(), anchors.end(), [=](const Anchor& a)
    {
        return a.observer == observer && a.surface == surface;
    });
    const Eigen::Vector3f position = eye.cwiseProduct(axes);
    if (it == anchors.end())
        it = anchors.insert(it, {observer, surface, frame, eye});
    it->frame = frame;
    if (extent < disk && (eye - it->origin).cwiseProduct(axes).norm() > 4.0f * extent)
        it->origin = eye;
    // Transport a fixed site tangent so grid orientation does not depend
    // on the time at which the view was opened.
    const Eigen::Vector3f site = it->origin.cwiseProduct(axes);
    const Eigen::Vector3f up = site.isZero() ? Eigen::Vector3f(0, 1, 0) : site.normalized();
    const Eigen::Vector3f tangent = up.unitOrthogonal();
    const Eigen::Vector3f axis = Eigen::Quaternionf::FromTwoVectors(up, sun) * tangent;
    Eigen::Matrix3f rotation;
    rotation.row(0) = axis.transpose();
    rotation.row(1) = sun.cross(axis).transpose();
    rotation.row(2) = -sun.transpose();

    // Project along the Sun onto a fixed tangent grid so moving sunlight
    // doesn't slide the samples across the ground. Avoid grazing projections.
    const float cosine = up.dot(sun);
    const float ground = std::clamp(4.0f * cosine - 1.0f, 0.0f, 1.0f)
                       * std::clamp(2.0f - extent / local, 0.0f, 1.0f);
    if (ground > 0.0f)
    {
        Eigen::Matrix<float, 2, 3> plane;
        plane.row(0) = tangent.transpose();
        plane.row(1) = up.cross(tangent).transpose();
        const Eigen::Vector2f projected = plane * sun;
        plane -= projected * up.transpose() / cosine;
        rotation.topRows<2>() += ground * (plane - rotation.topRows<2>());
    }

    // Keep distant receivers inside the wide map as the camera descends
    // and the forward offset shrinks, even in a nearly horizontal view.
    const float baseWidth = std::max(std::min(2.25f * gap, disk), 4.0f * local);
    const float width = std::lerp(std::max(screenExtent, baseWidth), baseWidth, detailWeight);
    magnification = Magnification * width / extent;
    // A low Sun can project distant ridges onto the local footprint. Keep
    // the previous 0.04-radius horizon without widening the map texels.
    const float range = std::max(std::min(width, disk) * 2.125f, radius * 0.04f);
    depthScale = width / range;
    const float texel = 2.0f * width / size;
    // Looking around must not move the sunward caster cutoff.
    const Eigen::Vector2f ahead = rotation.topRows<2>() * forward;
    const float orbital = std::clamp(2.0f * extent / disk - 1.0f, 0.0f, 1.0f);
    Eigen::Vector3f center = -orbital * (rotation * position);
    const float advance = std::clamp(1.25f * gap, 0.5f * extent / std::sqrt(2.0f), 0.85f * extent);
    center.head<2>() += ahead * (advance * (1.0f - orbital));
    // Center whole-disk snapping on the body without rotating the grid.
    Eigen::Vector3f relative = position;
    if (extent < disk)
    {
        // Subtract before scaling, just like terrainOffset in the vertex shader.
        relative = (eye - it->origin).cwiseProduct(axes);
        relative += up * (ground * (it->origin.norm() - 1.0f - 0.5f * (high + low)) * radius);
    }
    const Eigen::Vector2f offset = rotation.topRows<2>() * relative;
    center.head<2>() = ((center.head<2>() + offset) / texel).array().floor().matrix() * texel
                       + Eigen::Vector2f::Constant(0.5f * texel) - offset;
    clip.setIdentity();
    clip.topLeftCorner<3, 3>() = rotation * axes.asDiagonal();
    clip.topRightCorner<3, 1>() = -center;
    clip.topRows<2>() /= width;
    clip.row(2) /= range;
    // From altitude, aim the detail map at the ground rather than empty air.
    const float clearance = (eye.norm() - 1.0f - high) * radius;
    const float reach = std::max(0.75f * extent / (Magnification * std::sqrt(2.0f)), clearance);
    const Eigen::Vector2f nearCenter = ahead * reach;
    const float nearTexel = texel / magnification;
    const Eigen::Vector2f snapped = ((nearCenter + offset) / nearTexel).array().round().matrix() * nearTexel;
    focus = (snapped - offset - center.head<2>()) / (2.0f * width);
    focus = focus.cwiseMax(-0.375f).cwiseMin(0.375f);
    pixelSize = texel / radius;
    return true;
}

void
TerrainShadows::extend(TerrainView& view) const
{
    view.shadowClip = &clip;
    view.shadowPixelSize = pixelSize;
    if (detailWeight > 0.0f && detail->isValid())
    {
        view.shadowFocus = 2.0f * focus;
        view.shadowMagnification = magnification;
    }
}

void
TerrainShadows::drawMaps(GLsizei indices, GLsizei wideCount, GLsizei nearCount) const
{
    GLint framebuffer, viewport[4], function;
    GLfloat range[2];
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &framebuffer);
    glGetIntegerv(GL_VIEWPORT, viewport);
    glGetIntegerv(GL_DEPTH_FUNC, &function);
    glGetFloatv(GL_DEPTH_RANGE, range);
    const auto cull = glIsEnabled(GL_CULL_FACE);
    const auto scissor = glIsEnabled(GL_SCISSOR_TEST);
    const auto offset = glIsEnabled(GL_POLYGON_OFFSET_FILL);
    GLfloat factor, units;
    glGetFloatv(GL_POLYGON_OFFSET_FACTOR, &factor);
    glGetFloatv(GL_POLYGON_OFFSET_UNITS, &units);
#ifndef GL_ES
    GLint mode[2];
    glGetIntegerv(GL_POLYGON_MODE, mode);
    glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
#endif
    glDisable(GL_CULL_FACE);
    glDisable(GL_SCISSOR_TEST);
    // A neighboring caster can be much steeper than the receiver at a ridge.
    // Offset its depth by its own slope across the filter footprint.
    glEnable(GL_POLYGON_OFFSET_FILL);
    glPolygonOffset(3.0f, 0.0f);
    glDepthRange(0, 1);
    glDepthFunc(GL_LESS);
    const auto size = wide->width();
    glViewport(0, 0, size, size);
    auto draw = [&](const FramebufferObject& target, const Eigen::Matrix4f& matrix, GLsizei instances)
    {
        glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target.id());
        constexpr GLfloat clear = 1.0f;
        glClearBufferfv(GL_DEPTH, 0, &clear);
        depth->setMVPMatrices(Eigen::Matrix4f::Identity(), matrix);
        glDrawElementsInstanced(GL_TRIANGLES, indices, GL_UNSIGNED_SHORT, nullptr, instances);
    };
    draw(*wide, clip, wideCount);
    if (nearCount > 0)
    {
        Eigen::Matrix4f nearClip = clip;
        nearClip.topRightCorner<2, 1>() -= 2.0f * focus;
        nearClip.topRows<2>() *= magnification;
        draw(*detail, nearClip, nearCount);
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, framebuffer);
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glDepthRange(range[0], range[1]);
    glDepthFunc(function);
    glPolygonOffset(factor, units);
    if (!offset)
        glDisable(GL_POLYGON_OFFSET_FILL);
#ifndef GL_ES
    glPolygonMode(GL_FRONT_AND_BACK, mode[0]);
#endif
    if (scissor)
        glEnable(GL_SCISSOR_TEST);
    if (cull)
        glEnable(GL_CULL_FACE);
}

void
TerrainShadows::render(CelestiaGLProgram& program, GLsizei indices, GLsizei wideCount, GLsizei nearCount) const
{
    if (wideCount > 0)
        drawMaps(indices, wideCount, nearCount);
    auto bind = [](const FramebufferObject& target, int unit)
    {
        glActiveTexture(GL_TEXTURE0 + unit);
        glBindTexture(GL_TEXTURE_2D, target.depthTexture());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_COMPARE_MODE, GL_COMPARE_REF_TO_TEXTURE);
    };
    bind(*wide, WideUnit);
    if (nearCount > 0)
        bind(*detail, DetailUnit);
    glActiveTexture(GL_TEXTURE0);
    program.use();
    program.intParam("terrainWide") = WideUnit;
    program.intParam("terrainNear") = nearCount > 0 ? DetailUnit : WideUnit;
    program.floatParam("terrainDetailWeight") = detailWeight;
    program.mat4Param("terrainShadowClip") = clip;
    program.vec4Param("terrainShadowParams") =
        Eigen::Vector4f(focus.x(), focus.y(), nearCount > 0 ? magnification : 0.0f, wideCount > 0 ? depthScale : 0.0f);
}
}
