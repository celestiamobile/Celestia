#pragma once

#include <algorithm>
#include <span>
#include <vector>
#include <Eigen/Core>
#include "gltfanimation.h"

namespace celestia::engine
{
// Each glTF primitive is imported as one mesh. Keep its VAO and material
// together and reorder only the blended draws, not the underlying model.
class GltfDrawOrder
{
public:
    void add(unsigned int index, const Eigen::Vector3f& center)
    {
        m_slots.push_back(index);
        m_draws.push_back({ index, center, 0.0f });
    }

    void sort(const Eigen::Matrix4f* modelView, const cmod::Animation* animation = nullptr,
              std::span<const Eigen::Affine3d> pose = {})
    {
        m_next = 0;
        if (!modelView || m_draws.size() < 2)
            return;
        // Camera forward is -Z. Omit the common translation to retain
        // precision for models far from the camera.
        for (auto& draw : m_draws)
        {
            Eigen::Vector3f center = draw.center;
            if (animation)
                center = (animation->meshPose(draw.index, pose) * center.cast<double>()).cast<float>();
            draw.z = modelView->row(2).head<3>().dot(center);
        }
        std::sort(m_draws.begin(), m_draws.end(), [](const Draw& a, const Draw& b)
        {
            return a.z == b.z ? a.index < b.index : a.z < b.z;
        });
    }

    unsigned int index(unsigned int slot)
    {
        if (m_next < m_slots.size() && slot == m_slots[m_next])
            return m_draws[m_next++].index;
        return slot;
    }

private:
    struct Draw
    {
        unsigned int index;
        Eigen::Vector3f center;
        float z;
    };
    std::vector<unsigned int> m_slots;
    std::vector<Draw> m_draws;
    std::size_t m_next{ 0 };
};
}
