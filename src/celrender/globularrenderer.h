// globularrenderer.h
//
// Copyright (C) 2001-present, the Celestia Development Team
// Original version by Chris Laurel, Fridger Schrempp, and Toti
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <memory>
#include <vector>

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <celrender/commandencoder.h>

class Globular;
class Renderer;
class Texture;

namespace celestia::render
{

struct alignas(16) TidalParams
{
    static constexpr unsigned int Slot = 2;
    using Matrix = Eigen::Matrix<float, 4, 4, Eigen::DontAlign>;
    Matrix modelView, projection, mvp;
    Eigen::Vector4f screenAxes;
    Eigen::Vector3f diffuseLight{ Eigen::Vector3f::Zero() };
    float cameraExposure;
    Eigen::Vector3f kingProfile{ Eigen::Vector3f::Zero() };
    float brightness{};
    float pixelWeight{};
    float padding[3]{};
};

static_assert(sizeof(TidalParams) == 256);

struct alignas(16) GlobularParams
{
    static constexpr unsigned int Slot = 2;
    TidalParams::Matrix modelView, projection, mvp;
    // std140 stores each mat3 column in a vec4 slot.
    Eigen::Matrix<float, 4, 3, Eigen::DontAlign> transform;
    Eigen::Vector3f offset;
    float cameraExposure;
    Eigen::Vector3f starLight{ Eigen::Vector3f::Zero() };
    float samples{};
    Eigen::Vector2f starRadius{ Eigen::Vector2f::Zero() };
    float brightness{}, pixelWeight{};
    float scale{};
    float padding[3]{};
};

static_assert(sizeof(GlobularParams) == 304);

class GlobularRenderer
{
public:
    explicit GlobularRenderer(Renderer &renderer);
    ~GlobularRenderer();

    void add(const Globular *globular, const Eigen::Vector3f &offset, float brightness, float nearZ, float farZ);

    void update(const Eigen::Quaternionf &viewerOrientation, float pixelSize, float zoom);

    void render(gpu::RenderPassEncoder&);

    static float spritePadding(float dpi);

private:
    class FormManager;
    struct Object;

    void renderForm(const Object &obj, gpu::RenderPassEncoder&) const;

    // global state
    std::unique_ptr<FormManager> m_formManager;
    std::vector<Object>          m_objects;
    Renderer                    &m_renderer;

    // per-frame state
    Eigen::Quaternionf m_viewerOrientation{ Eigen::Quaternionf::Identity() };
    Eigen::Matrix3f    m_viewMat{ Eigen::Matrix3f::Identity() };
    float              m_pixelSize{ 1.0f };
    float              m_zoom{ 1.0f };
};

} // namespace celestia::render
