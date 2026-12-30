// rendcontext.h
//
// Copyright (C) 2004-2010, Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <Eigen/Core>
#include <Eigen/Geometry>

#include <celmodel/material.h>
#include <celmodel/mesh.h>

#include "shadermanager.h"

struct Atmosphere;
struct RenderInfo;
class Color;
class LightingState;
class Renderer;
class Texture;

namespace celestia::engine
{
struct MeshPass;
}

namespace celestia::gpu
{
class DataTexture;
class VertexObject;
class RenderTarget;
}

class RenderContext
{
public:
    using MeshPass = celestia::engine::MeshPass;

    explicit RenderContext(Renderer*);
    virtual ~RenderContext() = default;

    virtual void makeCurrent(const cmod::Material&) = 0;
    virtual void updateShader(const cmod::VertexDescription& desc, cmod::PrimitiveGroupType primType, bool gltf = false);
    virtual void drawGroup(celestia::gpu::VertexObject &vao, const cmod::PrimitiveGroup& group);
    virtual const Eigen::Matrix4f* getModelView() const { return nullptr; }
    virtual const Eigen::Matrix4f* getProjection() const { return nullptr; }
    bool canCullMesh() const;

    enum class MaterialColorSpace
    {
        sRGB,
        Linear,
    };

    const cmod::Material* getMaterial() const;
    bool hasAlphaTexture() const;
    float meshUnitsPerPixel{ -1.0f };
    void setMaterial(const cmod::Material*, MaterialColorSpace);
    void setAnimatedMesh(bool);
    void setMirrored(bool);
    virtual void setNodeTransform(const Eigen::Affine3f&, bool mirrored = false);
    void lock() { locked = true; }
    bool isLocked() const { return locked; }

    void setPointScale(float);
    float getPointScale() const;

protected:
    cmod::Color convertMaterialColor(const cmod::Color&) const;
    void bindUnlitGltf(const cmod::Material&, const Eigen::Matrix4f& projection,
                       const Eigen::Matrix4f& modelView, float scale);

    Renderer* renderer;
    MeshPass* meshPass{ nullptr };
    CelestiaGLProgram* meshProgram{ nullptr };
    bool animatedMesh{ false };
    bool clockwise{ false };
    cmod::BlendMode blendMode{ cmod::BlendMode::InvalidBlend };
    bool skipDraw{ false };
    bool usePointSize{ false };
    bool useStaticPointSize{ false };
    bool useNormals{ true };
    bool useColors{ false };
    bool useTexCoords{ true };

private:
    static const inline cmod::Material defaultMaterial{ };

    const cmod::Material* material{ &defaultMaterial };
    MaterialColorSpace materialColorSpace{ MaterialColorSpace::sRGB };
    bool locked{ false };
    float pointScale{ 1.0f };
};


class Shadow_RenderContext : public RenderContext
{
public:
    Shadow_RenderContext(Renderer*, CelestiaGLProgram&, const Eigen::Matrix4f& light = Eigen::Matrix4f::Identity(),
                         MeshPass* = nullptr, bool local = false);
    void setNodeTransform(const Eigen::Affine3f&, bool) override;
    void makeCurrent(const cmod::Material&) override;
    void drawGroup(celestia::gpu::VertexObject&, const cmod::PrimitiveGroup&) override;

private:
    CelestiaGLProgram& program;
    Eigen::Matrix4f lightMatrix;
    bool localShadow;
};


class GLSL_RenderContext : public RenderContext
{
public:
    GLSL_RenderContext(Renderer* r,
                       const LightingState& ls,
                       float _objRadius,
                       const Eigen::Quaternionf& orientation,
                       const Eigen::Matrix4f *_modelViewMatrix,
                       const Eigen::Matrix4f *_projectionMatrix);
    GLSL_RenderContext(Renderer* r,
                       const LightingState& ls,
                       const Eigen::Vector3f& _objScale,
                       const Eigen::Quaternionf& orientation,
                       const Eigen::Matrix4f *_modelViewMatrix,
                       const Eigen::Matrix4f *_projectionMatrix,
                       MeshPass* = nullptr);
    ~GLSL_RenderContext() override;

    const Eigen::Matrix4f* getModelView() const override { return modelViewMatrix; }
    const Eigen::Matrix4f* getProjection() const override { return projectionMatrix; }
    void makeCurrent(const cmod::Material&) override;
    void setLunarLambert(float);
    void setTextureCalibrationScale(float scale) { textureCalibrationScale = scale; }
    void setEmissiveScale(float scale) { emissiveScale = scale; }
    void setAtmosphere(const Atmosphere*, const RenderInfo&);
    void setShadowMap(const celestia::gpu::RenderTarget*, const Eigen::Matrix4f*);
    void setLocalShadow(const celestia::gpu::RenderTarget*, const celestia::engine::LocalShadowParams*);

private:
    void initLightingEnvironment();

    const LightingState& lightingState;
    const Atmosphere* atmosphere{ nullptr };
    const celestia::gpu::DataTexture* scatteringTexture{};
    float objRadius;
    float atmospherePlanetRadius{ 1.0f };
    const RenderInfo* atmosphereInfo{};
    Eigen::Vector3f objScale;
    Eigen::Quaternionf objOrientation;

    // extended material properties
    float lunarLambert{ 0.0f };
    float textureCalibrationScale{ 1.0f };
    float emissiveScale{ 1.0f };

    ShaderProperties modelShaderProps;
    const Eigen::Matrix4f *modelViewMatrix;
    const Eigen::Matrix4f *projectionMatrix;
    const Eigen::Matrix4f *lightMatrix { nullptr };
    const celestia::gpu::RenderTarget* shadowMap{ nullptr };
    const celestia::engine::LocalShadowParams* localShadow{};
    Texture* borderTexture{ nullptr };
};

class GLSLUnlit_RenderContext : public RenderContext
{
public:
    GLSLUnlit_RenderContext(Renderer* r,
                            const Eigen::Matrix4f *_modelViewMatrix,
                            const Eigen::Matrix4f *_projectionMatrix,
                            MeshPass* = nullptr);
    ~GLSLUnlit_RenderContext() override;

    const Eigen::Matrix4f* getModelView() const override { return modelViewMatrix; }
    const Eigen::Matrix4f* getProjection() const override { return projectionMatrix; }
    void makeCurrent(const cmod::Material&) override;
    void setEmissiveScale(float scale, bool isCalibrated) { emissiveScale = scale; calibrated = isCalibrated; }

private:
    void initLightingEnvironment();

    bool calibrated{ false };
    float emissiveScale{ 1.0f };

    ShaderProperties shaderProps;

    const Eigen::Matrix4f *modelViewMatrix;
    const Eigen::Matrix4f *projectionMatrix;
};
