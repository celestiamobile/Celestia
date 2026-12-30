// renderinfo.h
//
// Copyright (C) 2006, Chris Laurel <claurel@shatters.net>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <Eigen/Core>

#include <celutil/color.h>

class Texture;
namespace celestia::gpu { class RenderTarget; }
namespace celestia::engine { class TerrainRenderer; }

struct RenderInfo
{
    Texture* baseTex{ nullptr };
    Texture* bumpTex{ nullptr };
    Texture* nightTex{ nullptr };
    Texture* emissiveTex{ nullptr };
    Texture* glossTex{ nullptr };
    Texture* overlayTex{ nullptr };
    celestia::engine::TerrainRenderer* terrain{ nullptr };
    const celestia::gpu::RenderTarget* localShadowMap{ nullptr };
    celestia::gpu::RenderTarget* meshShadowMap{ nullptr };
    const Eigen::Matrix4f* preparedShadowMatrix{ nullptr };
    float localShadowDepthPerKm{ 0.0f };
    Eigen::Vector3f localShadowNear{ Eigen::Vector3f::Zero() };
    Eigen::Matrix4f localShadowMatrix{ Eigen::Matrix4f::Identity() };
    float planetRadius{ 1.0f };
    Eigen::Vector3f atmosphereOrigin{ Eigen::Vector3f::Zero() };
    Eigen::Matrix3f atmosphereScale{ Eigen::Matrix3f::Identity() };
    float terrainInnerRadius{ 1.0f };
    bool terrainScattering{ false };
    bool hasAtmosphereShell{ false };
    bool isMesh{ false };
    Color color{ 1.0f, 1.0f, 1.0f };
    Color uncoveredColor{ 1.0f, 1.0f, 1.0f }; // around regional photos on an untextured body
    Color specularColor{ 0.0f, 0.0f, 0.0f };
    float specularPower{ 0.0f };
    Eigen::Vector3f eyePos_obj{ Eigen::Vector3f::Zero() };
    Color ambientColor{ 0.0f, 0.0f, 0.0f };
    float lunarLambert{ 0.0f };
    float pixWidth{ 1.0f };
    float pointScale{ 1.0f };
    float meshUnitsPerPixel{ -1.0f };
    float emissiveScale{ 1.0f };
    float textureCalibrationScale{ 1.0f };
    float nightEmissiveScale{ 1.0f };
    float materialEmissiveScale{ 1.0f };
    bool isStar{ false };
};
