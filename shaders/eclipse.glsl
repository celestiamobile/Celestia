const float eclipseProfileSize = float(ECLIPSE_PROFILE_SIZE);
uniform highp sampler2D eclipseProfileTex;
uniform float eclipseLinearOutput;

float eclipseSegment(float angle)
{
    float a2 = angle * angle;
    return angle < 0.01 ? angle * a2 * (0.666666666667 + a2 * (-0.133333333333 + a2 * 0.012698412698))
                       : angle - sin(angle) * cos(angle);
}

float eclipseDiscVisibility(float a, float b, float d)
{
    float limb = d - b;
    if (b <= 0.0 || limb >= a) return 1.0;
    if (a <= 0.0) return limb >= 0.0 ? 1.0 : 0.0;
    if (-limb >= a) return 0.0;
    if (a - b >= d) return (a - b) * (a + b) / (a * a);
    float x = (limb * (d + b) + a * a) / (2.0 * d);
    float y = sqrt(max(0.0, (a - x) * (a + x)));
    float area = a * a * eclipseSegment(atan(y, x))
               + b * b * eclipseSegment(atan(y, d - x));
    return clamp(1.0 - area / (3.14159265359 * a * a), 0.0, 1.0);
}

// Preserve the dominant component for penumbrae just a few float ulps wide.
float eclipseRadius(vec2 center)
{
    vec2 components = abs(center);
    float major = max(components.x, components.y);
    if (major == 0.0)
        return 0.0;
    float ratio = min(components.x, components.y) / major;
    return major * sqrt(1.0 + ratio * ratio);
}

vec3 eclipseTransmission(vec2 center, vec4 geometry, float sourceRadius)
{
    vec3 transmission;
    if (geometry.z > 0.0)
    {
        float radius = geometry.x > 0.0 ? eclipseRadius(center) : length(center);
        if (radius >= geometry.z)
            return vec3(1.0);
        int row = int(geometry.w);
        int last = int(eclipseProfileSize) - 1;
        int i;
        if (geometry.x > 0.0)
        {
            // Adaptive rows store sorted distances in km. Find the last
            // sample at or below radius, skipping coincident contact points.
            i = 0;
            int hi = last;
            while (hi - i > 1)
            {
                int mid = (i + hi) / 2;
                if (texelFetch(eclipseProfileTex, ivec2(mid, row), 0).a <= radius)
                    i = mid;
                else
                    hi = mid;
            }
        }
        else
            i = min(int(radius / geometry.z * float(last)), last - 1);
        // GLES does not guarantee linear filtering for 32-bit float textures.
        vec4 a = texelFetch(eclipseProfileTex, ivec2(i, row), 0);
        vec4 b = texelFetch(eclipseProfileTex, ivec2(i + 1, row), 0);
        transmission = mix(a.rgb, b.rgb, clamp((radius - a.a) / (b.a - a.a), 0.0, 1.0));
    }
    else if (geometry.x < 0.0)
    {
        // Near the limb sourceRadius is signed. Recover each fragment's
        // axial distance and match SolarDiscAboveHorizon for point models.
        float sourceRatio = -geometry.x;
        float axial = sourceRadius / sourceRatio;
        float angular = asin(min(sourceRatio, 1.0));
        float radius = geometry.y;
        // Keep the small signed limb distance separate from the planet radius.
        float limb = geometry.w + center.x;
        float offset = eclipseRadius(vec2(radius + limb, center.y));
        float radialDelta = limb * (2.0 * radius + limb) + center.y * center.y;
        float tangent = sqrt(max(0.0, axial * axial + radialDelta));
        // GLSL atan(y, x) is undefined for x == 0 at the surface horizon.
        const float halfPi = 1.57079632679;
        float casterAngle = tangent == 0.0 ? halfPi : atan(radius, tangent);
        float separation = axial == 0.0 ? halfPi : atan(max(offset, 1e-10), axial);
        float elevation = separation - casterAngle;
        if (axial > 0.0 && tangent > 0.0)
            elevation = atan(radialDelta, axial * offset + radius * tangent);
        float fraction = eclipseSegment(acos(clamp(-elevation / angular, -1.0, 1.0))) / 3.14159265359;
        float blend = clamp(2.0 - casterAngle / (64.0 * angular), 0.0, 1.0);
        transmission = vec3(mix(fraction, eclipseDiscVisibility(angular, casterAngle, separation), blend));
    }
    else
        transmission = vec3(eclipseDiscVisibility(sourceRadius, geometry.y, eclipseRadius(center)));
    // Compatibility for legacy gamma-space lighting; linear rendering is preferred.
    return eclipseLinearOutput > 0.5 ? transmission : pow(max(transmission, vec3(0.0)), vec3(1.0 / 2.2));
}
