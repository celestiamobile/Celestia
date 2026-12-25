// Pack Mie and Rayleigh columns to share ray geometry and branches.
#ifdef SEPARATE_HEIGHTS
#define COLUMN vec2
#define INVERSE_HEIGHTS vec2(mieH, rayleighH)
#else
#define COLUMN float
#define INVERSE_HEIGHTS mieH
#endif
#ifdef TERRAIN_SCATTERING
#define TERRAIN_VIEW true
#else
#define TERRAIN_VIEW false
#endif

COLUMN chapmanAboveDatum(float r, float mu, bool terrainView)
{
    COLUMN inverseScaleHeight = INVERSE_HEIGHTS;
    mu = clamp(mu, -1.0, 1.0);
    COLUMN X = r * inverseScaleHeight;
    COLUMN density = exp(min((atmosphereRadius.z - r) * inverseScaleHeight, 0.0));
    COLUMN grazing = sqrt(1.5707963267948966 * X);
    // Match the tangent slope (-X) for short terrain paths. The ordinary
    // approximation overstates horizontal density when subtracting columns.
    if (terrainView)
    {
        COLUMN x = grazing * mu;
        COLUMN scale = 1.0 + (1.0 - 2.0 / 3.141592653589793) * x;
        return (density / inverseScaleHeight) * grazing * scale / (x * scale + (1.0 - mu * mu));
    }
    if (mu >= 0.0)
        return (density / inverseScaleHeight) * grazing / ((grazing - 1.0) * mu + 1.0);
    float sinZenith = sqrt(max(1.0e-8, 1.0 - mu * mu));
    COLUMN tangentDensity = exp(min((atmosphereRadius.z - r * sinZenith) * inverseScaleHeight, 0.0));
    COLUMN upward = (density / inverseScaleHeight) * grazing / ((grazing - 1.0) * (-mu) + 1.0);
    return max((2.0 * tangentDensity / inverseScaleHeight) * sqrt(1.5707963267948966 * X * sinZenith) - upward, 0.0);
}

#ifdef EXTEND_BELOW_DATUM
COLUMN chapmanToSpace(float r, float mu, bool terrainView)
{
    float base = atmosphereRadius.z;
    if (r >= base)
        return chapmanAboveDatum(r, mu, terrainView);
    float p = r * mu;
    float q = sqrt(p * p + (base - r) * (base + r));
    return (q - p) + chapmanAboveDatum(base, q / base, terrainView);
}
#else
#define chapmanToSpace chapmanAboveDatum
#endif

COLUMN chapmanToSpace(float r, float mu)
{
    return chapmanToSpace(r, mu, false);
}

#ifdef EXTEND_BELOW_DATUM
float solarVisibility(float radiusSq, float p, float width)
{
    float horizon = sqrt(max(0.0, radiusSq - solidRadius * solidRadius));
    return smoothstep(-width, width, p + horizon);
}

// An inward view ray can cross the datum even when both endpoints are above it.
COLUMN signedColumn(float r, float mu, bool terrainView)
{
    if (mu >= 0.0 || r < atmosphereRadius.z)
        return chapmanToSpace(r, mu, terrainView);
    float tangent = r * sqrt(max(0.0, 1.0 - mu * mu));
    return 2.0 * chapmanToSpace(tangent, 0.0, terrainView) - chapmanToSpace(r, -mu, terrainView);
}

COLUMN viewColumnToSpace(float r, float mu)
{
    return signedColumn(r, mu, TERRAIN_VIEW);
}

COLUMN solarColumn(float r, float mu)
{
    return solidRadius < atmosphereRadius.z ? signedColumn(r, mu, false) : chapmanToSpace(r, mu);
}
#endif

#ifndef MULTIPLE_SCATTERING
float chapmanFromAtmosphereBoundary(float mu, float grazing)
{
    return (atmosphereExtinctionThreshold / mieH) * grazing /
           ((grazing - 1.0) * clamp(mu, 0.0, 1.0) + 1.0);
}

float chapmanFromAtmosphereBoundaryWithScaleHeight(float mu, float columnScale, float grazing)
{
    return columnScale / ((grazing - 1.0) * clamp(mu, 0.0, 1.0) + 1.0);
}
#endif
