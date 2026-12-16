#pragma once

#include <vector>

#include "blackhole.h"
#include "glsupport.h"
#include "renderflags.h"
#include "staroctree.h"

class StarDatabase;
class DSODatabase;
class PointStarRenderer;

namespace celestia::engine
{

class BlackHoleSky
{
public:
    BlackHoleSky() = default;
    BlackHoleSky(const BlackHoleSky&) = delete;
    BlackHoleSky& operator=(const BlackHoleSky&) = delete;
    ~BlackHoleSky();
    void renderStars(const StarDatabase&, PointStarRenderer&, const Eigen::Vector3f&, float minimumIrradiance);
    BlackHoleLens lens;
    const Star* star{ nullptr };
    GLuint cube{ 0 };
    GLuint volumeCube{ 0 };
    bool volumetric{ false };
    bool calibrated{ false };
    const DSODatabase* dsoCatalog{ nullptr };
    bool complete{ false };
    float gain{ 0.0f };
    int dpi{ 0 };
    GLuint angles{ 0 };
    GLuint framebuffer{ 0 };
    Eigen::Vector3d center{ Eigen::Vector3d::Zero() };
    float exposure{ -1.0f };
    float magnitude{ 0.0f };
    RenderFlags flags{};

private:
    struct Candidate
    {
        std::uint32_t index;
        float distance;
        float irradiance;
        Eigen::Vector3f direction;
    };
    std::vector<Candidate> candidates;
    const StarOctree* catalog{ nullptr };
    Eigen::Vector3f catalogPosition{ Eigen::Vector3f::Zero() };
    float cutoff{ -1.0f };
    bool cached{ false };
};

} // namespace celestia::engine
