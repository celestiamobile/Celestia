// observer.cpp
//
// Copyright (C) 2001-2009, the Celestia Development Team
// Original version by Chris Laurel <claurel@gmail.com>
//
// This program is free software; you can redistribute it and/or
// modify it under the terms of the GNU General Public License
// as published by the Free Software Foundation; either version 2
// of the License, or (at your option) any later version.

#include "observer.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <numbers>
#include <numeric>

#include <celephem/orbit.h>
#include <celmath/ellipsoid.h>
#include <celmath/geomutil.h>
#include <celmath/intersect.h>
#include <celmath/mathlib.h>
#include <celmath/solve.h>
#include <celutil/r128.h>
#include "body.h"
#include "frame.h"
#include "frametree.h"
#include "location.h"
#include "star.h"
#include "timeline.h"

namespace astro = celestia::astro;
namespace math = celestia::math;

namespace
{

constexpr float VELOCITY_CHANGE_TIME = 0.25f;

bool isSurfaceLandmark(const Selection& selection)
{
    return (selection.location() && (selection.location()->getFeatureType() & Location::City)) ||
           (selection.body() && selection.body()->isTerrainMesh());
}

struct OrbitSurface
{
    OrbitSurface(const Selection& center, const Eigen::Vector3d& offset, double time) :
        eye(offset), axes(Eigen::Vector3d::Constant(center.radius())), radius(center.radius()),
        solid(center.body() || center.star())
    {
        const Body* body = center.body();
        if (body && body->isEllipsoid() && !body->isSphere() && body->getSemiAxes().minCoeff() > 0.0f)
        {
            rotation = body->getGeometryOrientationDouble() * body->getOrientation(time);
            eye = rotation * offset;
            axes = body->getSemiAxes().cast<double>();
            // The eye can be above the local datum but inside the equatorial sphere.
            if (!eye.isZero())
                radius = radiusAt(offset);
        }
    }

    double radiusAt(const Eigen::Vector3d& offset) const
    {
        return offset.norm() / (rotation * offset).cwiseQuotient(axes).norm();
    }

    std::optional<Eigen::Vector3d> intersect(const Eigen::Vector3d& direction) const
    {
        if (radius <= 0.0 || (solid && eye.norm() <= radius))
            return std::nullopt;

        Eigen::ParametrizedLine<double, 3> ray(eye, rotation * direction);
        double distance;
        if (!math::testIntersection(ray, math::Ellipsoidd(axes), distance))
            return std::nullopt;

        // Distant rays can produce off-surface intersections through roundoff.
        if (std::abs(ray.pointAt(distance).cwiseQuotient(axes).norm() - 1.0) > 1.0e-3)
            return std::nullopt;
        return distance * direction;
    }

    Eigen::Vector3d normal(const Eigen::Vector3d& hit) const
    {
        Eigen::Vector3d local = eye + rotation * hit;
        return rotation.conjugate() * local.cwiseQuotient(axes.cwiseProduct(axes));
    }

    Eigen::Vector3d pivotOffset(const Eigen::Vector3d& offset, const Eigen::Vector3d& hit,
                                const Eigen::Vector3d& surfaceNormal) const
    {
        // Blend the tangent pivot into the body center at a distance. The
        // weighted sum of squared distances stays constant during rotation,
        // so the reverse gesture gets the same weight.
        double major = axes.maxCoeff();
        Eigen::Vector3d tangent = surfaceNormal * (major * major) - hit;
        double limit = major + (tangent - offset).norm();
        double nearWeight = std::max(0.0, 4.0 * limit * limit - offset.squaredNorm());
        double farWeight = std::max(0.0, tangent.squaredNorm() - limit * limit);
        return offset + (tangent - offset) * (nearWeight / (nearWeight + farWeight));
    }

    // Spins about a symmetry axis leave the apparent shape unchanged.
    Eigen::Matrix3d cameraShape(const Eigen::Quaterniond& orientation) const
    {
        Eigen::Matrix3d basis = (orientation * rotation.conjugate()).toRotationMatrix() * axes.asDiagonal();
        return basis * basis.transpose();
    }

    Eigen::Quaterniond rotation{ Eigen::Quaterniond::Identity() };
    Eigen::Vector3d eye;
    Eigen::Vector3d axes;
    double radius;
    bool solid;
};

Eigen::Vector3d
slerp(double t, const Eigen::Vector3d& v0, const Eigen::Vector3d& v1)
{
    double r0 = v0.norm();
    double r1 = v1.norm();
    Eigen::Vector3d u = v0 / r0;
    Eigen::Vector3d end = v1 / r1;
    double cosTheta = std::clamp(u.dot(end), -1.0, 1.0);
    if (cosTheta > 1.0 - 1.0e-12)
        return v0 + t * (v1 - v0);

    Eigen::Vector3d n = u.cross(end);
    n.normalize();
    Eigen::Vector3d v = n.cross(u);
    if (v.dot(v1) < 0.0)
        v = -v;

    double theta = std::acos(cosTheta);
    double sThetaT;
    double cThetaT;
    math::sincos(theta * t, sThetaT, cThetaT);

    return (cThetaT * u + sThetaT * v) * math::lerp(r0, r1, t);
}

Eigen::Quaterniond
lookAtTarget(const Eigen::Quaterniond& initial, const Eigen::Vector3d& focus, const Eigen::Vector3d& up)
{
    if (focus.isZero())
        return initial;
    if (focus.cross(up).squaredNorm() < 1.0e-12 * focus.squaredNorm())
        return Eigen::Quaterniond::FromTwoVectors(initial * focus, -Eigen::Vector3d::UnitZ()) * initial;
    return math::LookAt<double>(Eigen::Vector3d::Zero(), focus, up);
}

class TravelExpFunc
{
public:
    TravelExpFunc(double d, double _s) : dist(d), s(_s) {};

    double operator()(double x) const
    {
        // return (1.0 / x) * (exp(x / 2.0) - 1.0) - 0.5 - dist / 2.0;
        return std::exp(x * s) * (x * (1.0 - s) + 1.0) - 1.0 - dist;
    }

private:
    double dist;
    double s;
};

// Return the preferred distance (in kilometers) for viewing an object
double
getPreferredDistance(const Selection& selection)
{
    switch (selection.getType())
    {
    case SelectionType::Body:
        // Handle reference points (i.e. invisible objects) specially, since the
        // actual radius of the point is meaningless. Instead, use the size of
        // bounding sphere of all child objects. This is useful for system
        // barycenters--the normal goto command will place the observer at
        // a viewpoint in which the entire system can be seen.
        if (selection.body()->getClassification() == BodyClassification::Invisible)
        {
            double r = selection.body()->getRadius();
            if (selection.body()->getFrameTree() != nullptr)
                r = selection.body()->getFrameTree()->boundingSphereRadius();
            return std::min(astro::lightYearsToKilometers(0.1), r * 5.0);
        }
        else
        {
            return 5.0 * selection.radius();
        }

    case SelectionType::DeepSky:
        return 5.0 * selection.radius();

    case SelectionType::Star:
        if (selection.star()->getVisibility())
            return 100.0 * selection.radius();
        else
        {
            // Handle star system barycenters specially, using the same approach as
            // for reference points in solar systems.
            auto orbitingStars = selection.star()->getOrbitingStars();
            double maxOrbitRadius = std::accumulate(orbitingStars.begin(), orbitingStars.end(), 0.0,
                                    [](double r, const Star* s)
                                    {
                                        const celestia::ephem::Orbit* orbit = s->getOrbit();
                                        return orbit == nullptr
                                            ? r
                                            : std::max(r, orbit->getBoundingRadius());
                                    });

            return maxOrbitRadius == 0.0 ? astro::AUtoKilometers(1.0) : maxOrbitRadius * 5.0;
        }

    case SelectionType::Location:
        {
            double maxDist = getPreferredDistance(selection.location()->getParentBody());
            return maxDist < 1.0
                ? maxDist
                : std::clamp(selection.location()->getSize() * 50.0, 1.0, maxDist);
        }

    default:
        return 1.0;
    }
}

// Given an object and its current distance from the camera, determine how
// close we should go on the next goto.
double
getOrbitDistance(const Selection& selection, double currentDistance)
{
    // If further than 10 times the preferrred distance, goto the
    // preferred distance.  If closer, zoom in 10 times closer or to the
    // minimum distance.
    double maxDist = getPreferredDistance(selection);
    double minDist = 1.01 * selection.radius();
    double dist = (currentDistance > maxDist * 10.0) ? maxDist : currentDistance * 0.1;

    return std::max(dist, minDist);
}

void
setJourneyTimesInterpolation(Observer::JourneyParams& journey,
                             double duration,
                             double accelTime,
                             double startInter,
                             double endInter)
{
    journey.duration = duration;
    journey.accelTime = accelTime;
    if (startInter < endInter)
    {
        journey.startInterpolation = startInter;
        journey.endInterpolation = endInter;
    }
    else
    {
        journey.startInterpolation = endInter;
        journey.endInterpolation = startInter;
    }
}

void
convertJourneyToFrame(Observer::JourneyParams& jparams, const ObserverFrame& frame, double simTime)
{
    // Convert to frame coordinates
    jparams.from = frame.convertFromUniversal(jparams.from, simTime);
    jparams.initialOrientation = frame.convertFromUniversal(jparams.initialOrientation, simTime);
    jparams.to = frame.convertFromUniversal(jparams.to, simTime);
    jparams.finalOrientation = frame.convertFromUniversal(jparams.finalOrientation, simTime);
}

inline Eigen::Vector3d
computeJourneyVector(const Observer::JourneyParams& journey)
{
    return journey.to.offsetFromKm(journey.from);
}

UniversalCoord
interpolatePositionLinear(const Observer::JourneyParams& journey,
                          double t,
                          double x)
{
    Eigen::Vector3d v = computeJourneyVector(journey);
    if (v.norm() == 0.0)
        return journey.from;

    v.normalize();
    return t < 0.5
        ? journey.from.offsetKm(v * x)
        : journey.to.offsetKm(-v * x);
}

UniversalCoord
interpolatePositionGreatCircle(const Observer::JourneyParams& journey,
                               const ObserverFrame* frame,
                               double simTime,
                               double t,
                               double x)
{
    Selection centerObj = frame->getRefObject();
    if (const Body* body = centerObj.body(); body)
        centerObj = body->getTimeline()->findPhase(simTime).getFrameTree()->getOwner();

    UniversalCoord ufrom  = frame->convertToUniversal(journey.from, simTime);
    UniversalCoord uto    = frame->convertToUniversal(journey.to, simTime);
    UniversalCoord origin = centerObj.getPosition(simTime);
    Eigen::Vector3d v0 = ufrom.offsetFromKm(origin);
    Eigen::Vector3d v1 = uto.offsetFromKm(origin);

    Eigen::Vector3d jv = computeJourneyVector(journey);
    if (jv.norm() == 0.0)
        return journey.from;

    x /= jv.norm();
    Eigen::Vector3d v = t < 0.5
        ? slerp(x, v0, v1)
        : slerp(x, v1, v0);

    return frame->convertFromUniversal(origin.offsetKm(v), simTime);
}

UniversalCoord
interpolatePositionCircularOrbit(const Observer::JourneyParams& journey,
                                 const ObserverFrame* frame,
                                 double simTime,
                                 double t)
{
    Selection centerObj = frame->getRefObject();

    UniversalCoord ufrom = frame->convertToUniversal(journey.from, simTime);
    UniversalCoord origin = centerObj.getPosition(simTime);

    Eigen::Vector3d v0 = ufrom.offsetFromKm(origin);

    if (computeJourneyVector(journey).norm() == 0.0)
        return journey.from;

    Eigen::Quaterniond q0(Eigen::Quaterniond::Identity());
    Eigen::Quaterniond q1 = journey.rotation1;
    UniversalCoord p = origin.offsetKm(q0.slerp(t, q1).conjugate() * v0);
    return frame->convertFromUniversal(p, simTime);
}

// Another interpolation method: accelerate exponentially, maintain a constant
// velocity for a period of time, then decelerate. The portion of the trip
// spent accelerating is controlled by the parameter journey.accelTime; a
// value of 1 means that the entire first half of the trip will be spent
// accelerating and there will be no coasting at constant velocity.
UniversalCoord
interpolatePosition(const Observer::JourneyParams& journey,
                    const ObserverFrame* frame,
                    double simTime,
                    double t)
{
    double u = t < 0.5 ? t * 2.0 : (1.0 - t) * 2.0;
    double x = u < journey.accelTime
        ? std::expm1(journey.expFactor * u) // expm1 == exp - 1
        : (std::exp(journey.expFactor * journey.accelTime) * (journey.expFactor * (u - journey.accelTime) + 1.0) - 1.0);

    // Keep the same eased fraction when the landmark endpoint moves.
    if (journey.landmarkOffset)
        x *= computeJourneyVector(journey).norm() / (2.0 * TravelExpFunc(0, journey.accelTime)(journey.expFactor));

    switch (journey.traj)
    {
    case Observer::TrajectoryType::Linear:
        return interpolatePositionLinear(journey, t, x);

    case Observer::TrajectoryType::GreatCircle:
        return interpolatePositionGreatCircle(journey, frame, simTime, t, x);

    case Observer::TrajectoryType::CircularOrbit:
        return interpolatePositionCircularOrbit(journey, frame, simTime, t);

    default:
        assert(0);
        return journey.from;
    }
}

Eigen::Quaterniond
interpolateOrientation(const Observer::JourneyParams& journey, double t)
{
    if (t < journey.startInterpolation)
        return journey.initialOrientation;

    if (t >= journey.endInterpolation)
        return journey.finalOrientation;

    // Smooth out the interpolation to avoid jarring changes in
    // orientation
    double v;
    if (journey.traj == Observer::TrajectoryType::CircularOrbit)
    {
        // In circular orbit mode, interpolation of orientation must
        // match the interpolation of position.
        v = t;
    }
    else
    {
        v = math::square(std::sin((t - journey.startInterpolation) /
                                    (journey.endInterpolation - journey.startInterpolation) *
                                    std::numbers::pi * 0.5));
    }

    return journey.initialOrientation.slerp(v, journey.finalOrientation);
}

// High-precision rotation using 64.64 fixed point path. Rotate uc by
// the rotation specified by unit quaternion q.
UniversalCoord
rotate(const UniversalCoord& uc, const Eigen::Quaterniond& q)
{
    Eigen::Matrix3d r = q.toRotationMatrix();
    UniversalCoord uc1;

    uc1.x = uc.x * R128(r(0, 0)) + uc.y * R128(r(1, 0)) + uc.z * R128(r(2, 0));
    uc1.y = uc.x * R128(r(0, 1)) + uc.y * R128(r(1, 1)) + uc.z * R128(r(2, 1));
    uc1.z = uc.x * R128(r(0, 2)) + uc.y * R128(r(1, 2)) + uc.z * R128(r(2, 2));

    return uc1;
}

/*! Convert a position from one frame to another.
 */
UniversalCoord
convert(const ObserverFrame::SharedConstPtr& fromFrame,
        const ObserverFrame::SharedConstPtr& toFrame,
        const UniversalCoord& uc,
        double t)
{
    // Perform the conversion fromFrame -> universal -> toFrame
    return toFrame->convertFromUniversal(fromFrame->convertToUniversal(uc, t), t);
}

/*! Convert an orientation from one frame to another.
*/
Eigen::Quaterniond
convert(const ObserverFrame::SharedConstPtr& fromFrame,
        const ObserverFrame::SharedConstPtr& toFrame,
        const Eigen::Quaterniond& q,
        double t)
{
    // Perform the conversion fromFrame -> universal -> toFrame
    return toFrame->convertFromUniversal(fromFrame->convertToUniversal(q, t), t);
}

} // end unnamed namespace

/*! Notes on the Observer class
 *  The values position and orientation are in observer's reference frame. positionUniv
 *  and orientationUniv are the equivalent values in the universal coordinate system.
 *  They must be kept in sync. Generally, it's position and orientation that are modified;
 *  after they're changed, the method updateUniversal is called. However, when the observer
 *  frame is changed, positionUniv and orientationUniv are not changed, but the position
 *  and orientation within the frame /do/ change. Thus, a 'reverse' update is necessary.
 *
 *  There are two types of 'automatic' updates to position and orientation that may
 *  occur when the observer's update method is called: updates from free travel, and
 *  updates due to an active goto operation.
 */

Observer::Observer(const std::shared_ptr<celestia::engine::ObserverSettings>& settings) :
    frame(std::make_shared<ObserverFrame>()),
    settings(settings)
{
    updateUniversal();
}

/*! Copy constructor. */
Observer::Observer(const Observer& o) :
    simTime(o.simTime),
    simTimeCompensation(o.simTimeCompensation),
    position(o.position),
    originalOrientation(o.originalOrientation),
    transformedOrientation(o.transformedOrientation),
    devicePoseQuaternion(o.devicePoseQuaternion),
    eulerDrivenOrientation(o.eulerDrivenOrientation),
    inputEulerAngles(o.inputEulerAngles),
    velocity(o.velocity),
    angularVelocity(o.angularVelocity),
    inputAngularVelocity(o.inputAngularVelocity),
    realTime(o.realTime),
    targetSpeed(o.targetSpeed),
    targetVelocity(o.targetVelocity),
    beginAccelTime(o.beginAccelTime),
    observerMode(o.observerMode),
    journey(o.journey),
    trackObject(o.trackObject),
    trackingOrientation(o.trackingOrientation),
    fov(o.fov),
    zoom(o.zoom),
    alternateZoom(o.alternateZoom),
    reverseFlag(o.reverseFlag),
    settings(o.settings),
    locationFilter(o.locationFilter),
    displayedSurface(o.displayedSurface)
{
    setFrame(o.frame);
    updateUniversal();
}

Observer& Observer::operator=(const Observer& o)
{
    simTime = o.simTime;
    simTimeCompensation = o.simTimeCompensation;
    position = o.position;
    originalOrientation = o.originalOrientation;
    devicePoseQuaternion = o.devicePoseQuaternion;
    eulerDrivenOrientation = o.eulerDrivenOrientation;
    inputEulerAngles = o.inputEulerAngles;
    transformedOrientation = o.transformedOrientation;
    velocity = o.velocity;
    angularVelocity = o.angularVelocity;
    inputAngularVelocity = o.inputAngularVelocity;
    frame = nullptr;
    realTime = o.realTime;
    targetSpeed = o.targetSpeed;
    targetVelocity = o.targetVelocity;
    beginAccelTime = o.beginAccelTime;
    observerMode = o.observerMode;
    journey = o.journey;
    trackObject = o.trackObject;
    trackingOrientation = o.trackingOrientation;
    fov = o.fov;
    zoom = o.zoom;
    alternateZoom = o.alternateZoom;
    reverseFlag = o.reverseFlag;
    settings = o.settings;
    locationFilter = o.locationFilter;
    displayedSurface = o.displayedSurface;

    setFrame(o.frame);
    updateUniversal();

    return *this;
}

/*! Get the current simulation time. The time returned is a Julian date,
 *  and the time standard is TDB.
 */
double
Observer::getTime() const
{
    return simTime;
}

/*! Get the current real time. The time returned is a Julian date,
 *  and the time standard is TDB.
 */
double
Observer::getRealTime() const
{
    return realTime;
}

/*! Set the simulation time (Julian date, TDB time standard)
*/
void
Observer::setTime(double jd)
{
    simTime = jd;
    simTimeCompensation = 0.0;
    updateUniversal();
}

/*! Return the position of the observer in universal coordinates. The origin
 *  The origin of this coordinate system is the Solar System Barycenter, and
 *  axes are defined by the J2000 ecliptic and equinox.
 */
UniversalCoord
Observer::getPosition() const
{
    return positionUniv;
}

/*! Set the position of the observer; position is specified in the universal
 *  coordinate system.
 */
void
Observer::setPosition(const UniversalCoord& p)
{
    positionUniv = p;
    position = frame->convertFromUniversal(p, getTime());
}

/*! Return the transformed orientation of the observer in the universal coordinate
 *  system.
 */
Eigen::Quaterniond
Observer::getOrientation() const
{
    return transformedOrientationUniv;
}

/*! Reduced precision version of `getOrientation()`
 */
Eigen::Quaternionf
Observer::getOrientationf() const
{
    return getOrientation().cast<float>();
}

/*! Reduced precision version of `setOrientation`
 */
void
Observer::setOrientation(const Eigen::Quaternionf& q)
{
    setOrientation(q.cast<double>());
}

/*! Set the transformed orientation of the observer. The orientation is specified in
 *  the universal coordinate system.
 */
void
Observer::setOrientation(const Eigen::Quaterniond& q)
{
    setOriginalOrientation(undoTransform(q));
}

/*! Reduced precision version of `setOriginalOrientation`
 */
void
Observer::setOriginalOrientation(const Eigen::Quaternionf& q)
{
    /*
    RigidTransform rt = frame.toUniversal(situation, getTime());
    rt.rotation = Quatd(q.w, q.x, q.y, q.z);
    situation = frame.fromUniversal(rt, getTime());
     */
    setOriginalOrientation(q.cast<double>());
}

/*! Set the non-transformed orientation of the observer. The orientation is specified in
 *  the universal coordinate system.
 */
void
Observer::setOriginalOrientation(const Eigen::Quaterniond& q)
{
    originalOrientationUniv = q;
    originalOrientation = frame->convertFromUniversal(q, getTime());
    updateOrientation();
}

const Eigen::Quaterniond&
Observer::getOrientationTransform() const
{
    return devicePoseQuaternion;
}

void
Observer::setOrientationTransform(const Eigen::Quaterniond& transform)
{
    devicePoseQuaternion = transform;
    updateOrientation();
}

/*! Apply the transform to the original orientation and reset transform.
 */
void
Observer::applyCurrentTransform()
{
    originalOrientationUniv = transformedOrientationUniv;
    originalOrientation = transformedOrientation;
    devicePoseQuaternion = Eigen::Quaterniond::Identity();
    inputEulerAngles = Eigen::Vector3d::Identity();
    eulerDrivenOrientation = Eigen::Quaterniond::Identity();
    updateOrientation();
}

/*! Get the velocity of the observer within the observer's reference frame.
 */
Eigen::Vector3d
Observer::getVelocity() const
{
    return velocity;
}

/*! Set the velocity of the observer within the observer's reference frame.
*/
void
Observer::setVelocity(const Eigen::Vector3d& v)
{
    velocity = v;
}

Eigen::Vector3d
Observer::getAngularVelocity() const
{
    return angularVelocity;
}

void
Observer::setAngularVelocity(const Eigen::Vector3d& v)
{
    angularVelocity = v;
}

Eigen::Vector3d
Observer::getInputAngularVelocity() const
{
    return inputAngularVelocity;
}

void
Observer::setInputAngularVelocity(const Eigen::Vector3d& v)
{
    inputAngularVelocity = v;
}

double
Observer::getArrivalTime() const
{
    if (observerMode != ObserverMode::Travelling)
        return realTime;

    return journey.startTime + journey.duration;
}

/*! Tick the simulation by dt seconds. Update the observer position
 *  and orientation due to an active goto command or non-zero velocity
 *  or angular velocity.
 */
void
Observer::update(double dt, double timeScale)
{
    realTime += dt;
    // Kahan summation preserves frame steps smaller than the spacing of
    // representable Julian dates far from J2000.
    const double step = (dt / 86400.0) * timeScale - simTimeCompensation;
    const double nextTime = simTime + step;
    simTimeCompensation = (nextTime - simTime) - step;
    simTime = nextTime;

    if (simTime < MinimumSimTime || simTime > MaximumSimTime)
    {
        simTime = std::clamp(simTime, MinimumSimTime, MaximumSimTime);
        simTimeCompensation = 0.0;
    }

    bool wasTravelling = observerMode == ObserverMode::Travelling;
    if (wasTravelling)
    {
        // Compute the fraction of the trip that has elapsed; handle zero
        // durations correctly by skipping directly to the destination.
        double t = 1.0;
        if (journey.duration > 0)
            t = std::clamp((realTime - journey.startTime) / journey.duration, 0.0, 1.0);

        if (journey.landmarkOffset)
            setLandmarkView();
        position = interpolatePosition(journey, frame.get(), simTime, t);
        if (journey.landmarkOffset && t < 1.0)
        {
            // Keep the approach plane's right axis while aiming from the current position.
            Eigen::Vector3d right = journey.finalOrientation.conjugate() * Eigen::Vector3d::UnitX();
            Eigen::Vector3d back = position.offsetFromKm(UniversalCoord::Zero()).normalized();
            journey.finalOrientation = lookAtTarget(journey.finalOrientation, -back, back.cross(right));
        }

        // Spherically interpolate the orientation over the first half
        // of the journey.
        originalOrientation = journey.orientationTransformInverse * interpolateOrientation(journey, t);

        // If the journey's complete, reset to manual control
        if (t == 1.0f)
        {
            if (journey.traj != TrajectoryType::CircularOrbit)
            {
                //situation = RigidTransform(journey.to, journey.finalOrientation);
                position = journey.to;
                originalOrientation = journey.orientationTransformInverse * journey.finalOrientation;
            }

            observerMode = ObserverMode::Free;
            setVelocity(Eigen::Vector3d::Zero());
        }
    }

    if (getVelocity() != targetVelocity)
    {
        double t = std::clamp((realTime - beginAccelTime) / VELOCITY_CHANGE_TIME, 0.0, 1.0);
        Eigen::Vector3d v = getVelocity() * (1.0 - t) + targetVelocity * t;

        // At some threshold, we just set the velocity to zero; otherwise,
        // we'll end up with ridiculous velocities like 10^-40 m/s.
        if (v.norm() < celestia::engine::MIN_SIG_LINEAR_SPEED)
            v = Eigen::Vector3d::Zero();
        setVelocity(v);
    }

    // Update the position
    position = position.offsetKm(getVelocity() * dt);

    // A completed journey already set this tick's orientation. The cached
    // transformedOrientation still belongs to the previous tick until updateUniversal().
    if (!wasTravelling && observerMode == ObserverMode::Free)
    {
        // Update the observer's orientation
        Eigen::Vector3d halfAV = getAngularVelocity() * 0.5;
        Eigen::Quaterniond dr = Eigen::Quaterniond(0.0, halfAV.x(), halfAV.y(), halfAV.z()) * transformedOrientation;
        Eigen::Quaterniond expectedOrientation = Eigen::Quaterniond(transformedOrientation.coeffs() + dt * dr.coeffs()).normalized();
        originalOrientation = undoTransform(expectedOrientation);

        // Update the input angular orientation transform
        if (inputAngularVelocity.norm() > celestia::engine::MIN_SIG_ANGULAR_SPEED)
        {
            inputEulerAngles += inputAngularVelocity * dt;
            // Clamp pitch between -90 and +90 to avoid gimbal lock
            inputEulerAngles[0] = std::clamp(std::remainder(inputEulerAngles[0], 2 * std::numbers::pi), -0.5 * std::numbers::pi + std::numeric_limits<double>::epsilon(), 0.5 * std::numbers::pi - std::numeric_limits<double>::epsilon());
            inputEulerAngles[1] = std::remainder(inputEulerAngles[1], 2 * std::numbers::pi);
            inputEulerAngles[2] = std::remainder(inputEulerAngles[2], 2 * std::numbers::pi);
            eulerDrivenOrientation = Eigen::AngleAxisd(inputEulerAngles[0], Eigen::Vector3d::UnitX()) *
                                     Eigen::AngleAxisd(inputEulerAngles[1], Eigen::Vector3d::UnitY()) *
                                     Eigen::AngleAxisd(inputEulerAngles[2], Eigen::Vector3d::UnitZ());
        }
    }

    updateUniversal();

    // Update orientation for tracking--must occur after updateUniversal(), as it
    // relies on the universal position and orientation of the observer.
    if (!trackObject.empty())
    {
        Eigen::Vector3d up = getOrientation().conjugate() * Eigen::Vector3d::UnitY();
        Eigen::Vector3d viewDir = trackObject.getPosition(getTime()).offsetFromKm(getPosition()).normalized();

        setOrientation(math::LookAt<double>(Eigen::Vector3d::Zero(), viewDir, up));
    }
}

void
Observer::updateOrientation()
{
    transformedOrientationUniv = transform(originalOrientationUniv);
    transformedOrientation = frame->convertFromUniversal(transformedOrientationUniv, getTime());
}

Eigen::Quaterniond
Observer::transform(const Eigen::Quaterniond& original) const
{
    return eulerDrivenOrientation * devicePoseQuaternion * original;
}

Eigen::Quaterniond
Observer::undoTransform(const Eigen::Quaterniond& transformed) const
{
    return devicePoseQuaternion.inverse() * eulerDrivenOrientation.inverse()  * transformed;
}

Selection
Observer::getTrackedObject() const
{
    return trackObject;
}

void
Observer::setTrackedObject(const Selection& sel)
{
    trackObject = sel;
}

const std::string&
Observer::getDisplayedSurface() const
{
    return displayedSurface;
}

void
Observer::setDisplayedSurface(std::string_view surf)
{
    displayedSurface = surf;
}

std::uint64_t
Observer::getLocationFilter() const
{
    return locationFilter;
}

void
Observer::setLocationFilter(std::uint64_t _locationFilter)
{
    locationFilter = _locationFilter;
}

void
Observer::reverseOrientation()
{
    setOrientation(getOrientation() * math::YRot180<double>);
    reverseFlag = !reverseFlag;
}

void
Observer::computeGotoParameters(const Selection& destination,
                                JourneyParams& jparams,
                                const Eigen::Vector3d& offset,
                                ObserverFrame::CoordinateSystem offsetCoordSys,
                                const Eigen::Vector3f& up,
                                ObserverFrame::CoordinateSystem upCoordSys)
{
    if (frame->getCoordinateSystem() == ObserverFrame::CoordinateSystem::PhaseLock)
        setFrame(ObserverFrame::CoordinateSystem::Ecliptical, destination);
    else
        setFrame(frame->getCoordinateSystem(), destination);

    UniversalCoord targetPosition = destination.getPosition(getTime());
    //Vector3d v = targetPosition.offsetFromKm(getPosition()).normalized();

    jparams.traj = TrajectoryType::Linear;
    jparams.startTime = realTime;

    // Right where we are now . . .
    jparams.from = getPosition();

    if (offsetCoordSys == ObserverFrame::CoordinateSystem::ObserverLocal)
    {
        jparams.to = targetPosition.offsetKm(transformedOrientationUniv.conjugate() * offset);
    }
    else
    {
        ObserverFrame offsetFrame(offsetCoordSys, destination);
        jparams.to = targetPosition.offsetKm(offsetFrame.getOrientation(getTime()).conjugate() * offset);
    }

    Eigen::Vector3d upd = up.cast<double>();
    if (upCoordSys == ObserverFrame::CoordinateSystem::ObserverLocal)
    {
        upd = transformedOrientationUniv.conjugate() * upd;
    }
    else
    {
        ObserverFrame upFrame(upCoordSys, destination);
        upd = upFrame.getOrientation(getTime()).conjugate() * upd;
    }

    jparams.initialOrientation = getOrientation();
    Eigen::Vector3d focus = targetPosition.offsetFromKm(jparams.to);
    jparams.finalOrientation = lookAtTarget(jparams.initialOrientation, focus, upd);

    double distance = jparams.from.offsetFromKm(jparams.to).norm() / 2.0;
    jparams.expFactor = math::solve_bisection(TravelExpFunc(distance, jparams.accelTime),
                                              0.0001, 100.0,
                                              1e-10).first;

    convertJourneyToFrame(jparams, *frame, getTime());
}

void
Observer::computeGotoParametersGC(const Selection& destination,
                                  JourneyParams& jparams,
                                  const Eigen::Vector3d& offset,
                                  ObserverFrame::CoordinateSystem offsetCoordSys,
                                  const Eigen::Vector3f& up,
                                  ObserverFrame::CoordinateSystem upCoordSys,
                                  const Selection& centerObj)
{
    setFrame(frame->getCoordinateSystem(), destination);

    UniversalCoord targetPosition = destination.getPosition(getTime());
    //Vector3d v = targetPosition.offsetFromKm(getPosition()).normalized();

    jparams.traj = TrajectoryType::GreatCircle;
    jparams.startTime = realTime;

    jparams.centerObject = centerObj;

    // Right where we are now . . .
    jparams.from = getPosition();

    ObserverFrame offsetFrame(offsetCoordSys, destination);
    Eigen::Vector3d offsetTransformed = offsetFrame.getOrientation(getTime()).conjugate() * offset;

    jparams.to = targetPosition.offsetKm(offsetTransformed);

    Eigen::Vector3d upd = up.cast<double>();
    if (upCoordSys == ObserverFrame::CoordinateSystem::ObserverLocal)
    {
        upd = transformedOrientationUniv.conjugate() * upd;
    }
    else
    {
        ObserverFrame upFrame(upCoordSys, destination);
        upd = upFrame.getOrientation(getTime()).conjugate() * upd;
    }

    jparams.initialOrientation = getOrientation();
    Eigen::Vector3d focus = targetPosition.offsetFromKm(jparams.to);
    jparams.finalOrientation = lookAtTarget(jparams.initialOrientation, focus, upd);

    double distance = jparams.from.offsetFromKm(jparams.to).norm() / 2.0;
    jparams.expFactor = math::solve_bisection(TravelExpFunc(distance, jparams.accelTime),
                                              0.0001, 100.0,
                                              1e-10).first;

    convertJourneyToFrame(jparams, *frame, getTime());
}

void
Observer::computeCenterParameters(const Selection& destination,
                                  JourneyParams& jparams,
                                  double centerTime) const
{
    UniversalCoord targetPosition = destination.getPosition(getTime());

    jparams.duration = centerTime;
    jparams.startTime = realTime;
    jparams.traj = TrajectoryType::Linear;

    // Don't move through space, just rotate the camera
    jparams.from = getPosition();
    jparams.to = jparams.from;

    Eigen::Vector3d up = getOrientation().conjugate() * Eigen::Vector3d::UnitY();

    jparams.initialOrientation = getOrientation();
    Eigen::Vector3d focus = targetPosition.offsetFromKm(jparams.to);
    jparams.finalOrientation = lookAtTarget(jparams.initialOrientation, focus, up);
    jparams.startInterpolation = 0;
    jparams.endInterpolation   = 1;

    jparams.accelTime = 0.5;
    jparams.expFactor = 0;

    convertJourneyToFrame(jparams, *frame, getTime());
}

void
Observer::computeCenterCOParameters(const Selection& destination,
                                    JourneyParams& jparams,
                                    double centerTime) const
{
    jparams.duration = centerTime;
    jparams.startTime = realTime;
    jparams.traj = TrajectoryType::CircularOrbit;

    jparams.centerObject = frame->getRefObject();
    jparams.expFactor = 0.5;

    Eigen::Vector3d v = destination.getPosition(getTime()).offsetFromKm(getPosition()).normalized();
    Eigen::Vector3d w = getOrientation().conjugate() * -Eigen::Vector3d::UnitZ();

    Selection centerObj = frame->getRefObject();
    UniversalCoord centerPos = centerObj.getPosition(getTime());
    //UniversalCoord targetPosition = destination.getPosition(getTime());

    auto q = Eigen::Quaterniond::FromTwoVectors(v, w);

    jparams.from = getPosition();
    jparams.to = centerPos.offsetKm(q.conjugate() * getPosition().offsetFromKm(centerPos));
    jparams.initialOrientation = getOrientation();
    jparams.finalOrientation = getOrientation() * q;

    jparams.startInterpolation = 0.0;
    jparams.endInterpolation = 1.0;

    jparams.rotation1 = q;

    convertJourneyToFrame(jparams, *frame, getTime());
}

/*! Center the selection by moving on a circular orbit arround
* the primary body (refObject).
*/
void
Observer::centerSelectionCO(const Selection& selection, double centerTime)
{
    if (!selection.empty() && !frame->getRefObject().empty())
    {
        // A surface landmark is not an orbit pivot. Use ordinary centering.
        if (isSurfaceLandmark(frame->getRefObject()))
            computeCenterParameters(selection, journey, centerTime);
        else
            computeCenterCOParameters(selection, journey, centerTime);
        startTraveling();
    }
}

Observer::ObserverMode
Observer::getMode() const
{
    return observerMode;
}

void
Observer::setMode(Observer::ObserverMode mode)
{
    observerMode = mode;
}

// Private method to convert coordinates when a new observer frame is set.
// Universal coordinates remain the same. All frame coordinates get updated, including
// the goto parameters.
void
Observer::convertFrameCoordinates(const ObserverFrame::SharedConstPtr &newFrame)
{
    double now = getTime();

    // Universal coordinates don't change.
    // Convert frame coordinates to the new frame.
    position = newFrame->convertFromUniversal(positionUniv, now);
    originalOrientation = newFrame->convertFromUniversal(originalOrientationUniv, now);
    transformedOrientation = newFrame->convertFromUniversal(transformedOrientationUniv, now);

    // Convert goto parameters to the new frame
    journey.from               = convert(frame, newFrame, journey.from, now);
    journey.initialOrientation = convert(frame, newFrame, journey.initialOrientation, now);
    journey.to                 = convert(frame, newFrame, journey.to, now);
    journey.finalOrientation   = convert(frame, newFrame, journey.finalOrientation, now);
}

/*! Set the observer's reference frame. The position of the observer in
*   universal coordinates will not change.
*/
void
Observer::setFrame(ObserverFrame::CoordinateSystem cs, const Selection& refObj, const Selection& targetObj)
{
    auto newFrame = std::make_shared<ObserverFrame>(cs, refObj, targetObj);
    convertFrameCoordinates(newFrame);
    frame = newFrame;
}

/*! Set the observer's reference frame. The position of the observer in
*  universal coordinates will not change.
*/
void
Observer::setFrame(ObserverFrame::CoordinateSystem cs, const Selection& refObj)
{
    setFrame(cs, refObj, Selection());
}

/*! Set the observer's reference frame. The position of the observer in
 *  universal coordinates will not change.
 */
void
Observer::setFrame(const ObserverFrame::SharedConstPtr& f)
{
    if (frame == f)
        return;

    if (frame)
        convertFrameCoordinates(f);
    frame = f;
}

/*! Get the current reference frame for the observer.
 */
const ObserverFrame::SharedConstPtr&
Observer::getFrame() const
{
    return frame;
}

/*! Rotate the observer about its center.
 */
void
Observer::rotate(const Eigen::Quaternionf& q)
{
    originalOrientation = undoTransform(q.cast<double>() * transformedOrientation);
    updateUniversal();
}

Selection
Observer::getOrbitCenter(const Selection& selection) const
{
    Selection center = frame->getRefObject();
    if (center.empty())
        center = selection;

    // A surface landmark can remain the frame reference without being the pivot.
    while (isSurfaceLandmark(center))
        center = center.frameParent(getTime());

    return center;
}

/*! Orbit around the reference object (if there is one.)  This involves changing
 *  both the observer's position and orientation. If there is no current center
 *  object, the specified selection will be used as the center of rotation, and
 *  the observer reference frame will be modified.
 */
void
Observer::orbit(const Selection& selection, const Eigen::Quaternionf& q)
{
    Selection center = getOrbitCenter(selection);
    if (frame->getRefObject().empty() && !center.empty())
        setFrame(frame->getCoordinateSystem(), selection);

    if (!center.empty())
    {
        // Get the focus position (center of rotation) in frame
        // coordinates; in order to make this function work in all
        // frames of reference, it's important to work in frame
        // coordinates.
        UniversalCoord focusPosition = center.getPosition(getTime());
        //focusPosition = frame.fromUniversal(RigidTransform(focusPosition), getTime()).translation;
        focusPosition = frame->convertFromUniversal(focusPosition, getTime());

        // v = the vector from the observer's position to the focus
        //Vec3d v = situation.translation - focusPosition;
        Eigen::Vector3d v = position.offsetFromKm(focusPosition);

        Eigen::Quaterniond qd = q.cast<double>();

        // To give the right feel for rotation, we want to premultiply
        // the current orientation by q.  However, because of the order in
        // which we apply transformations later on, we can't pre-multiply.
        // To get around this, we compute a rotation q2 such
        // that q1 * r = r * q2.
        Eigen::Quaterniond qd2 = transformedOrientation.conjugate() * qd * transformedOrientation;
        qd2.normalize();

        // Keep the clearance above the datum as the local radius changes.
        double distance = v.norm();
        Eigen::Vector3d rotated = qd2.conjugate() * v;
        if (center.body() && center.body()->isEllipsoid() && !center.body()->isSphere() && distance > 0.0)
        {
            auto toUniversal = frame->getOrientation(getTime()).conjugate();
            OrbitSurface surface(center, toUniversal * v, getTime());
            double nextRadius = surface.radiusAt(toUniversal * rotated);
            if (distance < surface.radius)
                distance *= nextRadius / surface.radius;
            else
                distance += nextRadius - surface.radius;
        }
        v = rotated.normalized() * distance;

        originalOrientation = undoTransform(transformedOrientation * qd2);
        position = focusPosition.offsetKm(v);
        updateUniversal();
    }
}

/*! Orbit around the reference object (if there is one.)  rotating the object with intersection point from
 *  a direction to another. If there is no intersection point, return false.
 */
bool
Observer::orbit(const Selection& selection, const Eigen::Vector3f &from, const Eigen::Vector3f &to)
{
    std::optional<DragAnchor> held;
    return dragSurface(selection, from, to, held) == DragResult::Moved;
}

Observer::DragResult
Observer::dragSurface(const Selection& selection, const Eigen::Vector3f& from, const Eigen::Vector3f& to,
                      std::optional<DragAnchor>& held)
{
    Selection center = getOrbitCenter(selection);
    if (center.empty())
    {
        held.reset();
        return DragResult::Miss;
    }

    // Both the center and the oriented rays must use universal coordinates.
    auto currentPosition = getPosition();
    Eigen::Vector3d offset = currentPosition.offsetFromKm(center.getPosition(getTime()));
    OrbitSurface surface(center, offset, getTime());
    Eigen::Quaterniond orientation = getOrientation();

    if (held && (held->center != center || held->tracked != trackObject || held->fov != getFOV() ||
                 (held->pointer - from).norm() > 1.0e-6f * getFOV() ||
                 held->frameOrientation.angularDistance(transformedOrientation) > 1.0e-9 ||
                 !held->centerOffset.isApprox(orientation * offset, 1.0e-9) ||
                 !held->shape.isApprox(surface.cameraShape(orientation), 1.0e-9)))
        held.reset();

    Eigen::Vector3d transformedFrom = orientation.conjugate() * (held ? held->ray : from).cast<double>();
    Eigen::Vector3d transformedTo = orientation.conjugate() * to.cast<double>();
    auto orbitStartPosition = surface.intersect(transformedFrom);
    if (!orbitStartPosition)
    {
        held.reset();
        return DragResult::Miss;
    }
    if (from == to)
    {
        if (held)
            return DragResult::Blocked;
        if (frame->getRefObject().empty())
            setFrame(frame->getCoordinateSystem(), selection);
        return DragResult::Moved;
    }

    Eigen::Quaterniond transform;
    if (center.body() && !center.body()->isSphere() && center.body()->isEllipsoid())
    {
        Eigen::Vector3d normal = surface.normal(*orbitStartPosition);
        // Keep the globe centered at a distance. Near the surface the eye
        // can be inside the grabbed point's sphere, so use a tangent pivot.
        bool tracked = trackObject == center;
        const Eigen::Vector3d eye = offset;
        if (!tracked)
        {
            if (!held && !surface.intersect(transformedTo))
                return DragResult::Miss;
            offset = surface.pivotOffset(eye, *orbitStartPosition, normal);
        }
        Eigen::Vector3d grabbed = offset + *orbitStartPosition;
        auto blocked = [&]()
        {
            if (held)
                held->pointer = to;
            else
                held = DragAnchor{ center, trackObject, from, to, getFOV(), transformedOrientation, orientation * eye,
                                   surface.cameraShape(orientation) };
            return DragResult::Blocked;
        };
        Eigen::Vector3d direction = transformedTo.normalized();
        double mid = -offset.dot(direction);
        double halfChordSquared = grabbed.squaredNorm() - (offset + mid * direction).squaredNorm();
        if (halfChordSquared < 0.0)
            return blocked();
        // A visible ellipsoid point can be on either side of this sphere.
        double distance = mid + std::copysign(std::sqrt(halfChordSquared), grabbed.dot(*orbitStartPosition));
        if (distance <= 0.0)
            return blocked();
        transform = Eigen::Quaterniond::FromTwoVectors(offset + distance * direction, grabbed);
        if (normal.dot(transform * direction) >= 0.0)
            return blocked();
        held.reset();
    }
    else
    {
        auto hit = surface.intersect(transformedTo);
        if (!hit.has_value())
            return DragResult::Miss;
        transform = Eigen::Quaterniond::FromTwoVectors(offset + *hit, offset + *orbitStartPosition);
    }
    // Rotate the eye about the pivot without inheriting intersection-distance error.
    auto newPosition = currentPosition.offsetKm(transform * offset - offset);
    if (newPosition.isOutOfBounds())
        return DragResult::Blocked;
    if (frame->getRefObject().empty())
        setFrame(frame->getCoordinateSystem(), selection);
    setPosition(newPosition);
    setOrientation((orientation * transform.conjugate()).normalized());
    return DragResult::Moved;
}

bool
Observer::orbitSurface(const Selection& selection, const Eigen::Vector3f& focus, float rotation, bool useRay)
{
    Selection center = getOrbitCenter(selection);

    if (center.getType() != SelectionType::Body && center.getType() != SelectionType::Star)
        return false;

    auto currentPosition = getPosition();
    Eigen::Quaterniond orientation = getOrientation();
    Eigen::Vector3d eye = currentPosition.offsetFromKm(center.getPosition(getTime()));
    OrbitSurface surface(center, eye, getTime());
    Eigen::Vector3d direction = orientation.conjugate() * focus.cast<double>().normalized();
    auto intersection = useRay ? surface.intersect(direction) : std::nullopt;
    if (intersection.has_value())
    {
        Eigen::Vector3d normal = surface.normal(*intersection);
        if (trackObject != center)
            eye = surface.pivotOffset(eye, *intersection, normal);
        Eigen::Vector3d axis = (eye + *intersection).normalized();
        Eigen::Quaterniond transform(Eigen::AngleAxisd(static_cast<double>(rotation), axis));
        Eigen::Vector3d relativeEye = transform * -intersection.value();
        if (frame->getRefObject().empty())
            setFrame(frame->getCoordinateSystem(), selection);
        // Stop at the last visible position instead of switching to a sky twist.
        if (normal.dot(relativeEye) > 0.0)
        {
            setPosition(currentPosition.offsetKm(*intersection + relativeEye));
            setOrientation((orientation * transform.conjugate()).normalized());
        }
        return true;
    }

    if (!center.body() || !center.body()->isEllipsoid() || surface.radius <= 0.0)
        return false;

    // Clearance is preserved during an orbit. Use a fixed radius so the
    // reverse gesture has the same blend even at a different latitude.
    double altitude = (eye.norm() - surface.radius) / surface.axes.minCoeff();
    if (altitude >= 1.0)
        return false;
    float blend = static_cast<float>(std::max(0.0, (altitude - 0.01) / 0.99));
    Eigen::Vector3f axis = focus.normalized();
    if (trackObject == center)
    {
        // Blend axes, not successive pitch and roll rotations, so tracking
        // preserves the twist and opposite inputs undo one another.
        const Eigen::Vector3f forward = -Eigen::Vector3f::UnitZ();
        auto tilt = Eigen::Quaternionf::FromTwoVectors(forward, axis);
        axis = Eigen::Quaternionf::Identity().slerp(blend, tilt) * forward;
        orbit(selection, Eigen::Quaternionf(Eigen::AngleAxisf(rotation, axis)));
        return true;
    }

    float orbitAngle = rotation * blend;
    if (orbitAngle != 0.0f)
        orbit(selection, Eigen::Quaternionf(Eigen::AngleAxisf(orbitAngle, axis)));
    else if (frame->getRefObject().empty())
        setFrame(frame->getCoordinateSystem(), selection);
    rotate(Eigen::Quaternionf(Eigen::AngleAxisf(rotation - orbitAngle, axis)));
    return true;
}

float
Observer::getOrbitCoarseness(const Selection& selection) const
{
    Selection center = getOrbitCenter(selection);
    if (!center.body() && !center.star())
        return 1.5f;

    Eigen::Vector3d offset = getPosition().offsetFromKm(center.getPosition(getTime()));
    double radius = OrbitSurface(center, offset, getTime()).radius;
    if (radius <= 0.0)
        return 1.5f;

    double altitude = offset.norm() - radius;
    if (center.body() && center.body()->isEllipsoid())
        return 1.5f * static_cast<float>(std::clamp(std::abs(altitude) / radius, 1.0e-6, 1.0));

    return altitude > 0.0 ? 1.5f * static_cast<float>(std::clamp(altitude / radius, 0.01, 1.0)) : 1.5f;
}

/*! Exponential camera dolly--move toward or away from the selected object
 * at a rate dependent on the observer's distance from the object.
 */
void
Observer::changeOrbitDistance(const Selection& selection, float d)
{
    scaleOrbitDistance(selection, std::exp(-d), std::nullopt);
}

void
Observer::scaleOrbitDistance(const Selection& selection, float scale, const std::optional<Eigen::Vector3f> &focus)
{
    // Dolly toward the reference itself, even when orbiting its parent.
    Selection center = frame->getRefObject();
    if (center.empty())
    {
        if (selection.empty())
            return;

        center = selection;
        setFrame(frame->getCoordinateSystem(), center);
    }

    UniversalCoord centerPosition = center.getPosition(getTime());

    // Determine distance and direction to the selected object
    auto currentPosition = getPosition();
    Eigen::Vector3d positionFromCenter = currentPosition.offsetFromKm(centerPosition);
    double currentDistance = positionFromCenter.norm();

    if (currentDistance == 0.0)
        return;

    OrbitSurface surface(center, positionFromCenter, getTime());
    // A zero clearance cannot grow multiplicatively. Start an outward
    // dolly at one millimeter, allowing for roundoff at the datum.
    bool atSurface = center.body() && center.body()->isEllipsoid() &&
                     std::abs(currentDistance - surface.radius) <= 1.0e-9;
    Eigen::Vector3d direction = -positionFromCenter / currentDistance;
    double span = currentDistance - surface.radius;
    if (span < 0.0)
        span = currentDistance * 0.5;
    else if (!atSurface && focus && surface.solid)
    {
        Eigen::Vector3d ray = getOrientation().conjugate() * focus->cast<double>().normalized();
        if (auto hit = surface.intersect(ray))
        {
            direction = ray;
            span = hit->norm();
        }
    }

    if (atSurface && scale >= 1.0f)
        return;
    double travel = atSurface ? -1.0e-6 / scale : span * (1.0 - 1.0 / scale);
    auto newPosition = currentPosition.offsetKm(direction * travel);
    position = frame->convertFromUniversal(newPosition, getTime());
    updateUniversal();
}

void
Observer::setTargetSpeed(float s)
{
    targetSpeed = s;
    Eigen::Vector3d v;

    if (reverseFlag)
        s = -s;
    if (trackObject.empty())
    {
        trackingOrientation = originalOrientationUniv;
        // Generate vector for velocity using current orientation
        // and specified speed.
        v = trackingOrientation.conjugate() * Eigen::Vector3d(0, 0, -s);
    }
    else
    {
        // Use tracking orientation vector to generate target velocity
        v = trackingOrientation.conjugate() * Eigen::Vector3d(0, 0, -s);
    }

    targetVelocity = v;
    initialVelocity = getVelocity();
    beginAccelTime = realTime;
}

float
Observer::getTargetSpeed() const
{
    return static_cast<float>(targetSpeed);
}

void
Observer::gotoJourney(const JourneyParams& params)
{
    journey = params;
    double distance = journey.from.offsetFromKm(journey.to).norm() / 2.0;
    journey.expFactor = math::solve_bisection(TravelExpFunc(distance, journey.accelTime),
                                              0.0001, 100.0,
                                              1e-10).first;
    journey.startTime = realTime;
    startTraveling();
}

void
Observer::startTraveling()
{
    journey.landmarkOffset.reset();
    journey.orientationTransformInverse = devicePoseQuaternion.inverse() * eulerDrivenOrientation.inverse();
    observerMode = ObserverMode::Travelling;
}

void
Observer::setLandmarkView()
{
    const Selection site = frame->getRefObject();
    if (!isSurfaceLandmark(site))
        return;
    const Selection parent = site.frameParent(simTime);
    if (!parent.body())
        return;

    const auto rotation = frame->getOrientation(simTime);
    const Eigen::Vector3d radial = site.getPosition(simTime).offsetFromKm(parent.getPosition(simTime));
    const Eigen::Vector3d up = rotation * radial.normalized();
    if (up.isZero())
        return;

    const auto body = rotation * parent.body()->getOrientation(simTime).conjugate();
    Eigen::Vector3d north = body * Eigen::Vector3d::UnitY();
    if (up.cross(north).squaredNorm() < 1.0e-12)
        north = body * Eigen::Vector3d::UnitX();
    const auto local = math::LookAt<double>(Eigen::Vector3d::Zero(), -up, north);
    if (!journey.landmarkOffset)
    {
        setTargetSpeed(0.0f);
        setVelocity(Eigen::Vector3d::Zero());
        // Preserve the approach side, looking north from overhead, with a 45-degree view.
        Eigen::Vector3d side = local * journey.from.offsetFromKm(UniversalCoord::Zero()).normalized();
        side.z() = 0.0;
        if (side.isZero(1.0e-6))
            side = -Eigen::Vector3d::UnitY();
        side.z() = side.norm();
        journey.landmarkOffset = side.normalized() * journey.to.distanceFromKm(UniversalCoord::Zero());
    }

    const Eigen::Vector3d offset = local.conjugate() * *journey.landmarkOffset;
    journey.to = UniversalCoord::Zero().offsetKm(offset);
    journey.finalOrientation = lookAtTarget(journey.initialOrientation, -offset, up);
}

void
Observer::gotoSelection(const Selection& selection,
                        double gotoTime,
                        const Eigen::Vector3f& up,
                        ObserverFrame::CoordinateSystem upFrame)
{
    gotoSelection(selection, gotoTime, 0.0, 0.5, AccelerationTime, up, upFrame);
}

void
Observer::gotoSelection(const Selection& selection,
                        double gotoTime,
                        double startInter,
                        double endInter,
                        double accelTime,
                        const Eigen::Vector3f& up,
                        ObserverFrame::CoordinateSystem upFrame)
{
    if (selection.empty())
        return;

    UniversalCoord pos = selection.getPosition(getTime());
    Eigen::Vector3d v = pos.offsetFromKm(getPosition());
    double distance = v.norm();

    double orbitDistance = getOrbitDistance(selection, distance);

    setJourneyTimesInterpolation(journey, gotoTime, accelTime, startInter, endInter);
    computeGotoParameters(selection, journey,
                          v * -(orbitDistance / distance),
                          ObserverFrame::CoordinateSystem::Universal,
                          up, upFrame);

    startTraveling();
}

/*! Like normal goto, except we'll follow a great circle trajectory.  Useful
 *  for travelling between surface locations, where we'd rather not go straight
 *  through the middle of a planet.
 */
void
Observer::gotoSelectionGC(const Selection& selection,
                          double gotoTime,
                          const Eigen::Vector3f& up,
                          ObserverFrame::CoordinateSystem upFrame)
{
    if (selection.empty())
        return;

    Selection centerObj = selection.frameParent(getTime());

    UniversalCoord pos = selection.getPosition(getTime());
    Eigen::Vector3d v = pos.offsetFromKm(centerObj.getPosition(getTime()));
    double distanceToCenter = v.norm();
    Eigen::Vector3d viewVec = pos.offsetFromKm(getPosition());
    double orbitDistance = getOrbitDistance(selection, viewVec.norm());

    if (selection.location() != nullptr)
    {
        double maintainDist = getPreferredDistance(centerObj);
        Eigen::Vector3d parentPos = centerObj.getPosition(getTime()).offsetFromKm(getPosition());
        double parentDist = parentPos.norm() - centerObj.radius();

        if (parentDist <= maintainDist && parentDist > orbitDistance)
            orbitDistance = parentDist;
    }

    setJourneyTimesInterpolation(journey, gotoTime, AccelerationTime, StartInterpolation, EndInterpolation);
    computeGotoParametersGC(selection, journey,
                            v * (orbitDistance / distanceToCenter),
                            ObserverFrame::CoordinateSystem::Universal,
                            up, upFrame,
                            centerObj);

    startTraveling();
}

void
Observer::gotoSelection(const Selection& selection,
                        double gotoTime,
                        double distance,
                        const Eigen::Vector3f& up,
                        ObserverFrame::CoordinateSystem upFrame)
{
    if (selection.empty())
        return;

    UniversalCoord pos = selection.getPosition(getTime());
    // The destination position lies along the line between the current
    // position and the star
    Eigen::Vector3d v = pos.offsetFromKm(getPosition());
    v.normalize();

    setJourneyTimesInterpolation(journey, gotoTime, AccelerationTime, StartInterpolation, EndInterpolation);
    computeGotoParameters(selection, journey,
                          v * -distance, ObserverFrame::CoordinateSystem::Universal,
                          up, upFrame);
    startTraveling();
}

void
Observer::gotoSelectionGC(const Selection& selection,
                          double gotoTime,
                          double distance,
                          const Eigen::Vector3f& up,
                          ObserverFrame::CoordinateSystem upFrame)
{
    if (selection.empty())
        return;

    Selection centerObj = selection.frameParent(getTime());

    UniversalCoord pos = selection.getPosition(getTime());
    Eigen::Vector3d v = pos.offsetFromKm(centerObj.getPosition(getTime()));
    v.normalize();

    // The destination position lies along a line extended from the center
    // object to the target object
    setJourneyTimesInterpolation(journey, gotoTime, AccelerationTime, StartInterpolation, EndInterpolation);
    computeGotoParametersGC(selection, journey,
                            v * -distance, ObserverFrame::CoordinateSystem::Universal,
                            up, upFrame,
                            centerObj);

    startTraveling();
}

/** Make the observer travel to the specified planetocentric coordinates.
 *  @param selection the central object
 *  @param gotoTime travel time in seconds of real time
 *  @param distance the distance from the center (in kilometers)
 *  @param longitude longitude in radians
 *  @param latitude latitude in radians
 */
void
Observer::gotoSelectionLongLat(const Selection& selection,
                               double gotoTime,
                               double distance,
                               float longitude,
                               float latitude,
                               const Eigen::Vector3f& up)
{
    if (selection.empty())
        return;

    double sphi;
    double cphi;
    math::sincos(-latitude + std::numbers::pi * 0.5, sphi, cphi);
    double stheta;
    double ctheta;
    math::sincos(static_cast<double>(longitude), stheta, ctheta);
    double x = ctheta * sphi;
    double y = cphi;
    double z = -stheta * sphi;
    setJourneyTimesInterpolation(journey, gotoTime, AccelerationTime, StartInterpolation, EndInterpolation);
    computeGotoParameters(selection, journey,
                          Eigen::Vector3d(x, y, z) * distance,
                          ObserverFrame::CoordinateSystem::BodyFixed,
                          up, ObserverFrame::CoordinateSystem::BodyFixed);

    startTraveling();
}

void
Observer::gotoLocation(const UniversalCoord& toPosition,
                       const Eigen::Quaterniond& toOrientation,
                       double duration)
{
    journey.traj = TrajectoryType::Linear;
    journey.startTime = realTime;
    journey.duration = duration;

    journey.from = position;
    journey.initialOrientation = transformedOrientation;
    journey.to = toPosition;
    journey.finalOrientation = transform(toOrientation);

    journey.startInterpolation = StartInterpolation;
    journey.endInterpolation   = EndInterpolation;

    journey.accelTime = AccelerationTime;
    double distance = journey.from.offsetFromKm(journey.to).norm() / 2.0;
    journey.expFactor = math::solve_bisection(TravelExpFunc(distance, journey.accelTime),
                                              0.0001, 100.0,
                                              1e-10).first;

    startTraveling();
}

void
Observer::getSelectionLongLat(const Selection& selection,
                              double& distance,
                              double& longitude,
                              double& latitude) const
{
    if (selection.empty())
        return;

    // Compute distance (km) and lat/long (degrees) of observer with
    // respect to currently selected object.
    ObserverFrame selFrame(ObserverFrame::CoordinateSystem::BodyFixed, selection);
    Eigen::Vector3d bfPos = selFrame.convertFromUniversal(positionUniv, getTime()).offsetFromKm(UniversalCoord::Zero());

    // Convert from Celestia's coordinate system
    double x = bfPos.x();
    double y = -bfPos.z();
    double z = bfPos.y();

    distance = bfPos.norm();
    longitude = math::radToDeg(std::atan2(y, x));
    latitude = math::radToDeg(std::numbers::pi * 0.5 - std::acos(std::clamp(z / distance, -1.0, 1.0)));
}

void
Observer::gotoSurface(const Selection& sel, double duration)
{
    ObserverFrame selFrame(ObserverFrame::CoordinateSystem::BodyFixed, sel);
    UniversalCoord bfPos = selFrame.convertFromUniversal(positionUniv, getTime());

    // Calculate the surface normal at the landing point (radial direction from center)
    Eigen::Vector3d surfaceNormal = bfPos.offsetFromKm(UniversalCoord::Zero()).normalized();

    // Position the observer just above the surface
    double height = 1.0001 * sel.radius();
    UniversalCoord nearSurfacePoint = UniversalCoord::Zero().offsetKm(surfaceNormal * height);

    Eigen::Quaterniond toOrientation;
    if (celestia::util::is_set(settings->flags, celestia::engine::ObserverFlags::AlignCameraToSurfaceOnLand))
    {
        // Get the current orientation in the body-fixed frame
        Eigen::Quaterniond currentOrientation = selFrame.convertFromUniversal(originalOrientationUniv, getTime());

        // Use the window's up direction (UnitY) as the forward direction
        Eigen::Vector3d windowUp = currentOrientation.conjugate() * Eigen::Vector3d::UnitY();

        // Project the window's up direction onto the surface plane to get the tangent direction
        Eigen::Vector3d tangentDirection = windowUp - surfaceNormal * surfaceNormal.dot(windowUp);

        // Fallback if the projection is too small. In this case the planet is
        // below or above us (likely not within viewport) so we can just use an
        // arbitrary orientation.
        if (tangentDirection.norm() < 0.1)
        {
            Eigen::Vector3d reference = (std::abs(surfaceNormal.dot(Eigen::Vector3d::UnitY())) < 0.9) ? Eigen::Vector3d::UnitY() : Eigen::Vector3d::UnitX();
            tangentDirection = surfaceNormal.cross(reference);
        }

        tangentDirection.normalize();
        toOrientation = math::LookAt<double>(Eigen::Vector3d::Zero(), tangentDirection, surfaceNormal);
    }
    else
    {
        Eigen::Vector3d v       = getPosition().offsetFromKm(sel.getPosition(getTime()));
        Eigen::Vector3d viewDir = originalOrientationUniv.conjugate() * -Eigen::Vector3d::UnitZ();
        Eigen::Vector3d up      = originalOrientationUniv.conjugate() * Eigen::Vector3d::UnitY();
        toOrientation = originalOrientationUniv;
        if (v.dot(viewDir) < 0.0)
        {
            toOrientation = math::LookAt<double>(Eigen::Vector3d::Zero(), up, v);
        }
        toOrientation = selFrame.convertFromUniversal(toOrientation, getTime());
    }
    gotoLocation(nearSurfacePoint, toOrientation, duration);
}

void
Observer::cancelMotion()
{
    observerMode = ObserverMode::Free;
}

void
Observer::centerSelection(const Selection& selection, double centerTime)
{
    if (selection.empty())
        return;

    computeCenterParameters(selection, journey, centerTime);
    startTraveling();
}

void
Observer::follow(const Selection& selection)
{
    setFrame(ObserverFrame::CoordinateSystem::Ecliptical, selection);
}

void
Observer::geosynchronousFollow(const Selection& selection)
{
    if (selection.body() != nullptr ||
        selection.location() != nullptr ||
        selection.star() != nullptr)
    {
        setFrame(ObserverFrame::CoordinateSystem::BodyFixed, selection);
    }
}

void
Observer::phaseLock(const Selection& selection)
{
    Selection refObject = frame->getRefObject();

    if (selection != refObject)
    {
        if (refObject.body() != nullptr || refObject.star() != nullptr)
            setFrame(ObserverFrame::CoordinateSystem::PhaseLock, refObject, selection);
    }
    else if (const Body* body = selection.body(); body)
    {
        // Selection and reference object are identical, so the frame is undefined.
        // We'll instead use the object's star as the target object.
        double t = getTime();
        setFrame(ObserverFrame::CoordinateSystem::PhaseLock,
                 selection,
                 body->getTimeline()->findPhase(t).getFrameTree()->getRoot(t));
    }
}

void
Observer::chase(const Selection& selection)
{
    if (selection.body() != nullptr || selection.star() != nullptr)
    {
        setFrame(ObserverFrame::CoordinateSystem::Chase, selection);
    }
}

float
Observer::getFOV() const
{
    return fov;
}

void
Observer::setFOV(float _fov)
{
    fov = _fov;
}

float
Observer::getZoom() const
{
    return zoom;
}

void
Observer::setZoom(float _zoom)
{
    zoom = _zoom;
}

float
Observer::getAlternateZoom() const
{
    return alternateZoom;
}

void
Observer::setAlternateZoom(float _alternateZoom)
{
    alternateZoom = _alternateZoom;
}

// Internal method to update the position and orientation of the observer in
// universal coordinates.
void
Observer::updateUniversal()
{
    UniversalCoord newPositionUniv = frame->convertToUniversal(position, simTime);
    if (newPositionUniv.isOutOfBounds())
    {
        // New position would take us out of range of the simulation. At this
        // point the positionUniv has not been updated, so will contain a position
        // within the bounds of the simulation. To make the coordinates consistent,
        // we recompute the frame-local position from positionUniv.
        position = frame->convertFromUniversal(positionUniv, simTime);
    }
    else
    {
        // We're in bounds of the simulation, so update the universal coordinate
        // to match the frame-local position.
        positionUniv = newPositionUniv;
    }

    originalOrientationUniv = frame->convertToUniversal(originalOrientation, simTime);
    updateOrientation();
}

/*! Create a new frame with the specified coordinate system and
 *  reference object. The targetObject is only needed for phase
 *  lock frames; the argument is ignored for other frames.
 */
ObserverFrame::ObserverFrame(CoordinateSystem coordSys,
                             const Selection& refObject,
                             const Selection& targetObject) :
    m_coordSys(coordSys),
    m_refObject(refObject),
    m_targetObject(targetObject)
{
}

/*! Create a new ObserverFrame with the specified reference frame.
 *  The coordinate system of this frame will be marked as unknown.
 */
ObserverFrame::ObserverFrame(const Selection& refObject,
                             const ReferenceFrame::SharedConstPtr &frame) :
    m_coordSys(CoordinateSystem::Unknown),
    m_frame(frame),
    m_refObject(refObject)
{
}

ObserverFrame::~ObserverFrame() = default;

/*! Convert from universal coordinates to frame coordinates. This method
 *  uses 64.64 fixed point arithmetic in conversion, and is thus /much/ slower
 *  than convertFromAstrocentric(), which works with double precision
 *  floating points values. For cases when the bodies are all in the same
 *  solar system, convertFromAstrocentric() should be used.
 */
UniversalCoord
ObserverFrame::convertFromUniversal(const UniversalCoord& uc, double tjd) const
{
    UniversalCoord uc1 = uc - m_refObject.getPosition(tjd);
    return rotate(uc1, getOrientation(tjd).conjugate());
}

/*! Convert from local coordinates to universal coordinates. This method
 *  uses 64.64 fixed point arithmetic in conversion, and is thus /much/ slower
 *  than convertFromAstrocentric(), which works with double precision
 *  floating points values. For cases when the bodies are all in the same
 *  solar system, convertFromAstrocentric() should be used.
 *
 *  To get the position of a solar system object in universal coordinates,
 *  it usually suffices to get the astrocentric position and then add that
 *  to the position of the star in universal coordinates. This avoids any
 *  expensive high-precision multiplication.
 */
UniversalCoord
ObserverFrame::convertToUniversal(const UniversalCoord& uc, double tjd) const
{
    return m_refObject.getPosition(tjd) + rotate(uc, getOrientation(tjd));
}

Eigen::Quaterniond
ObserverFrame::convertFromUniversal(const Eigen::Quaterniond& q, double tjd) const
{
    return q * getOrientation(tjd).conjugate();
}

Eigen::Quaterniond
ObserverFrame::convertToUniversal(const Eigen::Quaterniond& q, double tjd) const
{
    return q * getOrientation(tjd);
}

Eigen::Quaterniond
ObserverFrame::getOrientation(double tjd) const
{
    switch (m_coordSys)
    {
    case ObserverFrame::CoordinateSystem::Equatorial:
        return BodyMeanEquatorFrame(m_refObject).getOrientation(tjd);

    case ObserverFrame::CoordinateSystem::BodyFixed:
        return BodyFixedFrame(m_refObject).getOrientation(tjd);

    case ObserverFrame::CoordinateSystem::PhaseLock:
        return TwoVectorFrame(FrameVector(FrameVector::RelativePosition(m_refObject, m_targetObject)), 1,
                              FrameVector(FrameVector::RelativeVelocity(m_refObject, m_targetObject)), 2).getOrientation(tjd);


    case ObserverFrame::CoordinateSystem::Chase:
        {
            auto parent = m_refObject.frameParent(tjd);
            return TwoVectorFrame(FrameVector(FrameVector::RelativeVelocity(m_refObject, parent)), 1,
                                  FrameVector(FrameVector::RelativePosition(m_refObject, parent)), 2).getOrientation(tjd);
        }

    case ObserverFrame::CoordinateSystem::Unknown:
        return m_frame->getOrientation(tjd);

    default:
        // J2000 ecliptic
        return Eigen::Quaterniond::Identity();
    }
}
