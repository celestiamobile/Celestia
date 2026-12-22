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

#include "glsupport.h"
#include "shadermanager.h"

struct Atmosphere;
class Color;
class LightingState;
class Renderer;

namespace celestia::gl
{
class VertexObject;
}

class RenderContext
{
public:
    explicit RenderContext(Renderer*);
    virtual ~RenderContext() = default;

    virtual void makeCurrent(const cmod::Material&) = 0;
    virtual void updateShader(const cmod::VertexDescription& desc, cmod::PrimitiveGroupType primType, bool gltf = false);
    virtual void drawGroup(celestia::gl::VertexObject &vao, const cmod::PrimitiveGroup& group);
    virtual const Eigen::Matrix4f* getModelView() const { return nullptr; }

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
    virtual void setNodeTransform(const Eigen::Affine3f&, bool mirrored = false);
    void lock() { locked = true; }
    void unlock() { locked = false; }
    bool isLocked() const { return locked; }

    enum RenderPass
    {
        PrimaryPass,
        EmissivePass,
    };

    RenderPass getRenderPass() const { return renderPass; }
    void setRenderPass(RenderPass rp) { renderPass = rp; }

    void setPointScale(float);
    float getPointScale() const;

    void setCameraOrientation(const Eigen::Quaternionf& q);
    Eigen::Quaternionf getCameraOrientation() const;

protected:
    cmod::Color convertMaterialColor(const cmod::Color&) const;
    void bindUnlitGltf(const cmod::Material&, const Eigen::Matrix4f& projection,
                       const Eigen::Matrix4f& modelView, float scale);

    Renderer* renderer;
    CelestiaGLProgram* meshProgram{ nullptr };
    bool animatedMesh{ false };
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
    RenderPass renderPass{ PrimaryPass };
    float pointScale{ 1.0f };
    Eigen::Quaternionf cameraOrientation;  // required for drawing billboards
};


class Shadow_RenderContext : public RenderContext
{
public:
    Shadow_RenderContext(Renderer*, CelestiaGLProgram&, const Eigen::Matrix4f& light = Eigen::Matrix4f::Identity(),
                         GLenum cullFace = GL_FRONT);
    void setNodeTransform(const Eigen::Affine3f&, bool) override;
    void makeCurrent(const cmod::Material&) override;
    void drawGroup(celestia::gl::VertexObject&, const cmod::PrimitiveGroup&) override;

private:
    CelestiaGLProgram& program;
    Eigen::Matrix4f lightMatrix;
    GLenum cullFace;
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
                       const Eigen::Matrix4f *_projectionMatrix);
    ~GLSL_RenderContext() override;

    const Eigen::Matrix4f* getModelView() const override { return modelViewMatrix; }
    void makeCurrent(const cmod::Material&) override;
    void setLunarLambert(float);
    void setTextureCalibrationScale(float scale) { textureCalibrationScale = scale; }
    void setEmissiveScale(float scale) { emissiveScale = scale; }
    void setAtmosphere(const Atmosphere*, float planetRadius, bool hasShell);
    void setShadowMap(GLuint, GLuint, const Eigen::Matrix4f*, float biasScale = 1.0f,
                      bool local = false,
                      const Eigen::Vector3f &nearMap = Eigen::Vector3f::Zero());

private:
    void initLightingEnvironment();

    const LightingState& lightingState;
    const Atmosphere* atmosphere{ nullptr };
    GLuint scatteringTexture{ 0 };
    float objRadius;
    float atmospherePlanetRadius{ 1.0f };
    bool hasAtmosphereShell{ false };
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
    GLuint shadowMap { 0 };
    GLuint shadowMapWidth { 0 };
    float shadowBiasScale{ 1.0f };
    bool localShadowMap{ false };
    Eigen::Vector3f localShadowNear{ Eigen::Vector3f::Zero() };
};

class GLSLUnlit_RenderContext : public RenderContext
{
public:
    GLSLUnlit_RenderContext(Renderer* r,
                            const Eigen::Matrix4f *_modelViewMatrix,
                            const Eigen::Matrix4f *_projectionMatrix);
    ~GLSLUnlit_RenderContext() override;

    const Eigen::Matrix4f* getModelView() const override { return modelViewMatrix; }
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
