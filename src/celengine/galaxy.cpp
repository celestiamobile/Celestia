// galaxy.cpp
//
// Copyright (C) 2001-2009, the Celestia Development Team
// Original version by Chris Laurel, Fridger Schrempp, and Toti
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include <celrender/capabilities.h>
#include <algorithm>
#include <fmt/format.h>

#include <celmath/intersect.h>
#include <celmath/ray.h>
#include <celutil/associativearray.h>
#include <celutil/gettext.h>
#include <celutil/logger.h>
#include <celutil/stringutils.h>
#include "galaxy.h"
#include "galaxyform.h"
#include "galaxylight.h"
#include "render.h"

using namespace std::string_view_literals;

namespace engine = celestia::engine;
namespace math = celestia::math;
namespace util = celestia::util;

using celestia::engine::GalacticFormManager;

struct GalaxyTypeName
{
    const char* name;
    GalaxyType type;
};

constexpr std::array GalaxyTypeNames =
{
    GalaxyTypeName{ "Irr", GalaxyType::Irr },
    GalaxyTypeName{ "S0",  GalaxyType::S0 },
    GalaxyTypeName{ "Sa",  GalaxyType::Sa },
    GalaxyTypeName{ "Sb",  GalaxyType::Sb },
    GalaxyTypeName{ "Sc",  GalaxyType::Sc },
    GalaxyTypeName{ "SBa", GalaxyType::SBa },
    GalaxyTypeName{ "SBb", GalaxyType::SBb },
    GalaxyTypeName{ "SBc", GalaxyType::SBc },
    GalaxyTypeName{ "E0",  GalaxyType::E0 },
    GalaxyTypeName{ "E1",  GalaxyType::E1 },
    GalaxyTypeName{ "E2",  GalaxyType::E2 },
    GalaxyTypeName{ "E3",  GalaxyType::E3 },
    GalaxyTypeName{ "E4",  GalaxyType::E4 },
    GalaxyTypeName{ "E5",  GalaxyType::E5 },
    GalaxyTypeName{ "E6",  GalaxyType::E6 },
    GalaxyTypeName{ "E7",  GalaxyType::E7 },
};

float Galaxy::lightGain = 0.0f;

float Galaxy::getDetail() const
{
    return detail;
}

void Galaxy::setDetail(float d)
{
    detail = d;
}

const char* Galaxy::getType() const
{
    return GalaxyTypeNames[static_cast<std::size_t>(type)].name;
}

void Galaxy::setType(const std::string& typeStr)
{
    type = GalaxyType::Irr;
    auto iter = std::find_if(std::begin(GalaxyTypeNames), std::end(GalaxyTypeNames),
                             [&](const GalaxyTypeName& g) { return compareIgnoringCase(g.name, typeStr) == 0; });
    if (iter != std::end(GalaxyTypeNames))
        type = iter->type;
}

void Galaxy::setForm(const std::filesystem::path& customTmpName, const std::filesystem::path& resDir)
{
    if (customTmpName.empty())
    {
        form = static_cast<int>(type);
    }
    else
    {
        if (std::filesystem::path fullName = resDir / customTmpName; std::filesystem::exists(fullName))
            form = GalacticFormManager::get()->getCustomForm(fullName);
        else
            form = GalacticFormManager::get()->getCustomForm(std::filesystem::path("models") / customTmpName);
    }
}

std::string Galaxy::getDescription() const
{
    return fmt::format(fmt::runtime(_("Galaxy (Hubble type: {})")), getType());
}

DeepSkyObjectType Galaxy::getObjType() const
{
    return DeepSkyObjectType::Galaxy;
}

int Galaxy::getFormId() const
{
    return form;
}

bool Galaxy::pick(const Eigen::ParametrizedLine<double, 3>& ray,
                  double& distanceToPicker,
                  double& cosAngleToBoundCenter) const
{
    return pick(ray, distanceToPicker, cosAngleToBoundCenter, false);
}

bool Galaxy::pick(const Eigen::ParametrizedLine<double, 3>& ray,
                  double& distanceToPicker,
                  double& cosAngleToBoundCenter,
                  bool volume) const
{
    if (!isVisible())
        return false;

    Eigen::Vector3f axes;
    if (volume && hasVolume())
    {
        axes = engine::galaxyLightAxes(type, getAbsoluteMagnitude());
    }
    else
    {
        const auto* galacticForm = GalacticFormManager::get()->getForm(form);
        if (galacticForm == nullptr)
            return false;
        // Sprite blobs have finite size when drawn.
        axes = galacticForm->scale.array() + kRadiusCorrection;
    }
    if (type > GalaxyType::Irr && type < GalaxyType::E0)
        axes.y() = kMaxSpiralThickness;
    Eigen::Matrix3d rotation = getOrientation().cast<double>().toRotationMatrix();
    return math::testIntersection(
        math::transformRay(Eigen::ParametrizedLine<double, 3>(ray.origin() - getPosition(), ray.direction()),
                           rotation),
        math::Ellipsoidd((axes * getRadius()).cast<double>()),
        distanceToPicker,
        cosAngleToBoundCenter);
}

bool
Galaxy::loadDetails(const util::AssociativeArray* params,
                    const std::filesystem::path& resPath,
                    engine::GeometryPaths&)
{
    setDetail(params->getNumber<float>("Detail").value_or(1.0f));

    if (const auto* typeName = params->getString("Type"); typeName != nullptr)
        setType(*typeName);


    if (auto customTmpName = params->getPath("CustomTemplate"sv); customTmpName.has_value())
        setForm(customTmpName.value(), resPath);
    else
        setForm({});

    loadRenderer(*params, resPath, false);
    return true;
}

void Galaxy::loadRenderer(const util::AssociativeArray& params, const std::filesystem::path& resPath, bool modify)
{
    if (params.getValue("GalaxyRenderer"))
    {
        const auto* mode = params.getString("GalaxyRenderer");
        if (mode && compareIgnoringCase(*mode, "Sprite") == 0)
        {
            model.reset();
            return;
        }
        if (!mode || compareIgnoringCase(*mode, "Volumetric") != 0)
        {
            util::GetLogger()->warn("Invalid GalaxyRenderer.\n");
            return;
        }
        if (modify && model && !params.getValue("GalaxyModel"))
            return;
    }
    else if (!params.getValue("GalaxyModel"))
    {
        if (modify)
            util::GetLogger()->warn("Modify Galaxy requires GalaxyModel or GalaxyRenderer.\n");
        return;
    }
    if (auto replacement = engine::loadGalaxyModel(*this, params, resPath, modify))
        model = std::move(replacement);
}

GalaxyType Galaxy::getGalaxyType() const
{
    return type;
}

float Galaxy::getBrightnessCorrection(const Eigen::Vector3f &offset) const
{
    Eigen::Quaternionf orientation = getOrientation().conjugate();

    // corrections to avoid excessive brightening if viewed e.g. edge-on
    float brightness_corr = 1.0f;
    if (type != GalaxyType::Irr && (type < GalaxyType::E0 || type > GalaxyType::E3)) // all galaxies, except ~round elliptics and irregular
    {
        float cosi      = (orientation * Eigen::Vector3f::UnitY()).dot(offset) / offset.norm();
        brightness_corr = std::max(0.2f, std::sqrt(std::abs(cosi)));
        if (type > GalaxyType::E3) // only elliptics with higher ellipticities
        {
            float cosi      = (orientation * Eigen::Vector3f::UnitX()).dot(offset) / offset.norm();
            brightness_corr = std::max(0.45f, brightness_corr * std::abs(cosi));
        }
    }

    float btot = (type == GalaxyType::Irr || type >= GalaxyType::E0) ? 2.5f : 5.0f;
    if (celestia::gpu::sRGBRendering())
        btot /= 7.0f; // sRGB rendering causes galaxies to appear excessively bright; scale down to match original appearance
    return btot * brightness_corr;
}

RenderFlags Galaxy::getRenderMask() const
{
    return RenderFlags::ShowGalaxies;
}

RenderLabels Galaxy::getLabelMask() const
{
    return RenderLabels::GalaxyLabels;
}

void Galaxy::increaseLightGain()
{
    lightGain = std::min(1.0f, lightGain + 0.05f);
}

void Galaxy::decreaseLightGain()
{
    lightGain = std::max(0.0f, lightGain - 0.05f);
}

float Galaxy::getLightGain()
{
    return lightGain;
}

void Galaxy::setLightGain(float lg)
{
    lightGain = std::clamp(lg, 0.0f, 1.0f);
}

std::ostream& operator<<(std::ostream& s, const GalaxyType& sc)
{
    return s << GalaxyTypeNames[static_cast<std::size_t>(sc)].name;
}
