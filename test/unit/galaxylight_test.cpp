// Copyright (C) 2026-present, the Celestia Development Team
// Licensed under the GNU General Public License, version 2 or later.

#include <algorithm>
#include <celengine/galaxy.h>
#include <celengine/galaxyform.h>
#include <celengine/galaxylight.h>
#include <cmath>
#include <doctest.h>
#include <numbers>

namespace
{

using celestia::engine::GalacticForm;
using celestia::engine::GalaxyLightModel;

double
luminosity(const GalaxyLightModel &model)
{
    double sum = 0;
    for (const auto &voxel : model.data())
    {
        CHECK(voxel.allFinite());
        CHECK((voxel.array() >= 0).all());
        sum += model.isSeparableDisk() ? voxel.head<3>().sum() : voxel.y();
    }
    if (model.isSeparableDisk())
        return sum * 4 / (model.size().x() * model.size().z()) + model.diskBulgeFraction();
    return sum * 8 * model.bounds().prod() / model.size().prod();
}

} // namespace

TEST_SUITE_BEGIN("Galaxy light");

TEST_CASE("Smooth and clumpy populations conserve catalog luminosity")
{
    GalacticForm form;
    for (auto type : { GalaxyType::E0, GalaxyType::S0, GalaxyType::Sb, GalaxyType::Irr })
    {
        CAPTURE(static_cast<int>(type));
        GalaxyLightModel model(form, type);
        if (!model.isAnalytic())
            CHECK(luminosity(model) == doctest::Approx(1).epsilon(2e-6));
        if (type == GalaxyType::E0)
        {
            CHECK(model.color().x() > model.color().z());
            for (const auto &direction : { Eigen::Vector3f::UnitX().eval(),
                                           Eigen::Vector3f::UnitY().eval(),
                                           Eigen::Vector3f(1, 2, 3).normalized().eval() })
                CHECK(model.projectedLight(direction).y() == doctest::Approx(1).epsilon(.003));
            Eigen::Vector3f outside
                = model.integrate(Eigen::Vector3f(0, 0, 2), -Eigen::Vector3f::UnitZ());
            Eigen::Vector3f inside
                = model.integrate(Eigen::Vector3f::Zero(), -Eigen::Vector3f::UnitZ());
            CHECK(inside.y() == doctest::Approx(outside.y() * .5).epsilon(.004));
            CHECK(model.integrate(Eigen::Vector3f(2, 0, 2), -Eigen::Vector3f::UnitZ()).isZero());
        }
    }
}

TEST_CASE("Internal extinction reddens and dims an edge-on stellar disk")
{
    GalacticForm     form;
    GalaxyLightModel model(form, GalaxyType::Sb);
    auto             face = model.projectedLight(Eigen::Vector3f::UnitY());
    auto             edge = model.projectedLight(Eigen::Vector3f::UnitX());
    CHECK(face.y() < 1);
    CHECK(edge.y() < face.y() * .9f);
    CHECK(edge.x() / edge.z() > face.x() / face.z());
    auto front = model.projectedLight(Eigen::Vector3f(1, 2, 3));
    auto back  = model.projectedLight(Eigen::Vector3f(1, -2, 3));
    CHECK(front.y() == doctest::Approx(back.y()).epsilon(.002));
    for (int steps : { 64, 128, 192 })
    {
        auto ray = model.integrate(Eigen::Vector3f(0, 0, 2), -Eigen::Vector3f::UnitZ(), steps);
        CHECK(ray.allFinite());
        CHECK(ray.y() > 0);
    }
    for (const auto &direction : { Eigen::Vector3f(1, 0, 0),
                                   Eigen::Vector3f(0, 0, 1),
                                   Eigen::Vector3f(1, .04f, .2f),
                                   Eigen::Vector3f(.7f, .3f, .4f),
                                   Eigen::Vector3f(0, 1, 0) })
    {
        CAPTURE(direction.y());
        CHECK(
            model.distantLight(direction).y()
            == doctest::Approx(model.projectedLight(direction).y()).epsilon(.025));
    }
}

TEST_CASE("Custom templates retain their asymmetric emission structure")
{
    GalacticForm form;
    form.surfaceWidth = form.surfaceHeight = 32;
    form.surface.resize(32 * 32);
    for (int y = 0; y < 32; ++y)
        for (int x = 0; x < 32; ++x)
        {
            float px    = -1 + (x + .5f) / 16;
            float pz    = 1 - (y + .5f) / 16;
            float value = std::exp(-20 * ((px + .45f) * (px + .45f) + (pz - .2f) * (pz - .2f)));
            form.surface[y * 32 + x] = static_cast<std::uint8_t>(255 * value);
        }
    GalaxyLightModel model(form, GalaxyType::Sb, true);
    CHECK(luminosity(model) == doctest::Approx(1).epsilon(2e-6));
    CHECK(
        model.sample(Eigen::Vector3f(-.45f, .03f, .2f)).y()
        > 4 * model.sample(Eigen::Vector3f(.45f, .03f, .2f)).y());
    std::fill(form.surface.begin(), form.surface.end(), 0);
    GalaxyLightModel empty(form, GalaxyType::Sb, true);
    CHECK(empty.sample(Eigen::Vector3f::Zero()).isZero());
    CHECK(empty.color().isZero());
}

TEST_CASE("Disk bulges fade continuously beyond the thin disk")
{
    GalacticForm form;
    for (auto type : { GalaxyType::S0, GalaxyType::Sb, GalaxyType::SBb })
    {
        CAPTURE(static_cast<int>(type));
        GalaxyLightModel model(form, type);
        auto             ray = [&](float height)
        { return model.integrate(Eigen::Vector3f(0, height, 2), -Eigen::Vector3f::UnitZ()).y(); };
        float below = ray(.349f);
        float above = ray(.351f);
        CHECK(above > .95f * below);
        CHECK(above < below);
        CHECK(ray(.5f) > 0);
        CHECK(ray(.5f) < above);
        CHECK(ray(.9f) < 1e-6f * below);
    }
}

TEST_CASE("Milky Way separates local catalog starlight from its unresolved disk")
{
    GalacticForm form;
    form.isMilkyWay = true;
    GalaxyLightModel model(form, GalaxyType::SBc, true);
    CHECK(model.isSeparableDisk());
    CHECK(luminosity(model) == doctest::Approx(1).epsilon(2e-6));
    Eigen::Vector3f sol(.5544f, 0, 0);
    auto            full       = model.integrate(sol, Eigen::Vector3f::UnitY());
    auto            unresolved = model.integrate(sol, Eigen::Vector3f::UnitY(), 128, .1034f);
    CHECK(unresolved.y() > 0);
    CHECK(unresolved.y() < .1f * full.y());
    CHECK(unresolved.allFinite());
    auto distant = model.integrate(Eigen::Vector3f(0, 5, 0), -Eigen::Vector3f::UnitY());
    auto distantUnresolved
        = model.integrate(Eigen::Vector3f(0, 5, 0), -Eigen::Vector3f::UnitY(), 128, .1034f);
    CHECK(distantUnresolved.y() == doctest::Approx(distant.y()).epsilon(.001));
}

TEST_CASE("Spiral disks fade before the volume boundary and have asymmetric structure")
{
    GalacticForm form;
    for (auto type : { GalaxyType::Sb, GalaxyType::Sc, GalaxyType::SBb })
    {
        CAPTURE(static_cast<int>(type));
        GalaxyLightModel model(form, type);
        const auto       size      = model.size();
        double           outer     = 0;
        double           middle    = 0;
        double           total     = 0;
        double           asymmetry = 0;
        for (int z = 0; z < size.z(); ++z)
            for (int x = 0; x < size.x(); ++x)
            {
                float radius
                    = std::hypot(-1 + 2 * (x + .5f) / size.x(), -1 + 2 * (z + .5f) / size.z());
                double column   = 0;
                double opposite = 0;
                for (int y = 0; y < size.y(); ++y)
                {
                    const auto &a = model.data()[(z * size.y() + y) * size.x() + x];
                    const auto &b
                        = model.data()
                              [((size.z() - z - 1) * size.y() + y) * size.x() + size.x() - x - 1];
                    column += model.isSeparableDisk() ? a.head<3>().sum() : a.y();
                    opposite += model.isSeparableDisk() ? b.head<3>().sum() : b.y();
                }
                total += column;
                asymmetry += std::abs(column - opposite);
                if (radius > .8f)
                    outer += column;
                else if (radius > .5f && radius < .7f)
                    middle += column;
            }
        CAPTURE(outer / middle);
        CAPTURE(asymmetry / total);
        CHECK(outer < .15 * middle);
        CHECK(asymmetry > .15 * total);
    }
}

TEST_SUITE_END();
