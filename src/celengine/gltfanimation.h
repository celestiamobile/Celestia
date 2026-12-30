#pragma once

#include <array>
#include <memory>
#include <span>
#include <vector>
#include <Eigen/Geometry>

struct cgltf_data;
namespace celestia::engine { struct GeometryInfo; }

namespace cmod
{
class Model;

struct Animation
{
    enum Path { Translation, Rotation, Scale };
    struct Track
    {
        enum Interpolation { Step, Linear, Cubic } interpolation;
        std::vector<double> times;
        std::vector<Eigen::Vector4d> values;
        Eigen::Vector4d sample(double, Path) const;
        Eigen::AlignedBox3d range() const;
    };
    struct Node
    {
        std::size_t parent;
        Eigen::Affine3d rest;
        Eigen::Quaterniond rotation;
        Eigen::Vector3d scale;
        std::array<std::shared_ptr<Track>, 3> tracks;
        Eigen::Affine3d local(double) const;
    };

    std::vector<Node> nodes;
    std::vector<std::size_t> order;
    std::vector<std::size_t> meshNodes;
    std::vector<Eigen::Vector3d> meshOrigins;
    Eigen::Vector3d origin = Eigen::Vector3d::Zero();
    Eigen::Vector3d offset = Eigen::Vector3d::Zero();
    double scale{ 1.0 };
    double epoch{};
    double rate{};
    double duration{};
    bool loop{};
    float cullingRadius{};

    bool prepareMeshes(Model&);
    double clipTime(double seconds) const;
    Eigen::Affine3d meshPose(std::size_t mesh, std::span<const Eigen::Affine3d> pose) const;
    void evaluate(double seconds, std::vector<Eigen::Affine3d>& pose, std::vector<int>* winding = nullptr) const;
};
}

namespace celestia::engine
{
std::shared_ptr<cmod::Animation> readGltfAnimation(const cgltf_data&, const GeometryInfo&,
                                                  std::vector<Eigen::Affine3d>&);
}
