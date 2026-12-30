// interactioninertia.h
//
// Copyright (C) 2026-present, the Celestia Development Team
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#pragma once

#include <algorithm>
#include <cmath>
#include <deque>
#include <optional>

#include <Eigen/Geometry>

namespace celestia
{

class InteractionInertia
{
public:
    explicit InteractionInertia(double timestamp) :
        eventTime(timestamp),
        lastMotionTime(timestamp)
    {
        if (std::isfinite(timestamp))
            samples.push_back({ timestamp, Eigen::Vector3d::Zero(), Eigen::Vector2d::Zero() });
        else
            cancel();
    }

    void resetSamples()
    {
        samples.clear();
    }

    void update(double timestamp)
    {
        if (!dragging)
            return;

        if (!std::isfinite(timestamp) || timestamp < eventTime)
        {
            cancel();
            return;
        }

        if (timestamp - eventTime > SampleWindow)
            samples.clear();
        eventTime = timestamp;
    }

    void record(Eigen::Quaterniond rotation, const Eigen::Vector2d& screenDelta, bool orbit)
    {
        if (!dragging)
            return;

        if (!rotation.coeffs().allFinite() || !std::isfinite(rotation.squaredNorm()) ||
            rotation.squaredNorm() < 0.5 ||
            !screenDelta.allFinite() || (orbitMode.has_value() && *orbitMode != orbit))
        {
            cancel();
            return;
        }

        orbitMode = orbit;
        rotation.normalize();
        if (rotation.w() < 0.0)
            rotation.coeffs() = -rotation.coeffs();
        Eigen::AngleAxisd angle(rotation);
        auto delta = (angle.axis() * angle.angle()).eval();
        if (delta.squaredNorm() > 0.0)
            lastMotionTime = eventTime;

        if (samples.empty())
        {
            // The first movement after a block may catch up to a held anchor.
            samples.push_back({ eventTime, Eigen::Vector3d::Zero(), Eigen::Vector2d::Zero() });
            return;
        }

        Sample sample{ eventTime, samples.back().rotation + delta, samples.back().screen + screenDelta };
        if (samples.back().time == eventTime)
            samples.back() = sample;
        else
            samples.push_back(sample);

        while (samples.size() > 2 && samples[1].time < eventTime - SampleWindow)
            samples.pop_front();
    }

    void release(double timestamp, double inputAge = 0.0)
    {
        if (!dragging)
            return;
        dragging = false;
        if (samples.size() < 2 || !orbitMode.has_value() || !std::isfinite(timestamp) ||
            !std::isfinite(inputAge) || inputAge < 0.0 || inputAge > MaxFrameTime ||
            timestamp < eventTime || timestamp - lastMotionTime > StaleRelease)
            return;

        const auto& first = samples.front();
        double span = timestamp - first.time;
        if (span < 0.008)
            return;

        double screenSpeed = (samples.back().screen - first.screen).norm() / span;
        velocity = (samples.back().rotation - first.rotation) / span;
        double angularSpeed = velocity.norm();
        if (!std::isfinite(screenSpeed) || !std::isfinite(angularSpeed) ||
            screenSpeed < MinScreenSpeed || angularSpeed < 1.0e-9)
        {
            velocity.setZero();
            return;
        }

        velocity *= std::min({ 1.0, MaxScreenSpeed / screenSpeed, MaxAngularSpeed / angularSpeed });
        velocity *= std::exp(-Decay * inputAge);
        // Stop once velocity reaches one percent of its release value.
        remainingTime = std::log(100.0) / Decay - inputAge;
        samples.clear();
    }

    Eigen::Quaternionf advance(double dt)
    {
        if (!coasting())
            return Eigen::Quaternionf::Identity();
        if (!std::isfinite(dt) || dt < 0.0 || dt > MaxFrameTime)
        {
            cancel();
            return Eigen::Quaternionf::Identity();
        }

        dt = std::min(dt, remainingTime);
        double fraction = -std::expm1(-Decay * dt);
        Eigen::Vector3d displacement = velocity * (fraction / Decay);
        velocity *= 1.0 - fraction;
        remainingTime = std::max(0.0, remainingTime - dt);
        double angle = displacement.norm();
        return angle > 0.0
            ? Eigen::Quaternionf(Eigen::AngleAxisd(angle, displacement / angle).cast<float>())
            : Eigen::Quaternionf::Identity();
    }

    void cancel()
    {
        dragging = false;
        remainingTime = 0.0;
        velocity.setZero();
        samples.clear();
    }

    bool coasting() const { return remainingTime > 0.0; }
    bool isDragging() const { return dragging; }
    bool isOrbit() const { return orbitMode.value_or(false); }

private:
    struct Sample
    {
        double time;
        Eigen::Vector3d rotation;
        Eigen::Vector2d screen;
    };

    static constexpr double SampleWindow = 0.1;
    static constexpr double StaleRelease = 0.08;
    static constexpr double MaxFrameTime = 0.25;
    static constexpr double Decay = 0.6931471805599453 / 0.18;
    // Screen speed is viewport heights/second; angular speed is radians/second.
    static constexpr double MinScreenSpeed = 0.1;
    static constexpr double MaxScreenSpeed = 3.0;
    static constexpr double MaxAngularSpeed = 4.0;

    std::deque<Sample> samples;
    double eventTime;
    double lastMotionTime;
    double remainingTime{ 0.0 };
    Eigen::Vector3d velocity{ Eigen::Vector3d::Zero() };
    std::optional<bool> orbitMode;
    bool dragging{ true };
};

} // namespace celestia
