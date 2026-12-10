# Lunar eclipse illumination

The OpenGL renderer's resolved lit surfaces use the visible area of the finite
stellar disk for eclipse attenuation. Umbra, penumbra, annular eclipses and transits follow the
same geometry; the penumbra is no longer a linear brightness ramp.
Planet-on-ring shadows retain their separate legacy approximation.

## Atmospheric refraction

Geometric totality is dark. To illuminate it, an occluder's atmosphere must
specify its surface refractivity (`n - 1`) and its density scale height in km:

```ssc
Modify "Earth" "Sol"
{
    Atmosphere
    {
        Refractivity 0.000277
        RefractionScaleHeight 8
    }
}
```

An installable example is in `docs/examples/lunar-eclipse.ssc`. Place it in an
SSC add-on loaded after the standard solar-system catalog. These two properties
preserve the existing atmosphere's other settings. Both must be positive when
enabling refraction; `Refractivity 0` disables it. Invalid overrides report an
error and preserve the previous refraction settings.

The existing RGB `Rayleigh`, `Absorption`, `Mie`, `MieAbsorption`, `RayleighScaleHeight` and
`MieScaleHeight` describe extinction. Legacy atmospheres without a separate
`RayleighScaleHeight` use `MieScaleHeight` for both. Absorption follows the
Rayleigh density profile. A layer with zero scattering and absorption needs
no scale height. Without extinction, refraction alone does not redden the Moon.
For Earth catalogs with only precomputed sky data, add explicit extinction
parameters inside the example's `Atmosphere` block:

```ssc
Rayleigh [ 0.004847 0.01149 0.02870 ]
RayleighScaleHeight 8.5
Absorption [ 0.00407 0.00254 0.00001 ]
Mie 0.01
MieScaleHeight 1.2
```

No atmosphere is assumed to be terrestrial merely because it has a sky color.

The model integrates rays through a spherical exponential refractive index,
`n(r) = 1 + Refractivity * exp(-(r - R) / RefractionScaleHeight)`.
The invariant `n(r) * r * sin(zenith)` determines each ray's impact parameter.
Numerical integration gives bending and RGB optical depth along the curved ray.
Incident ray annuli are integrated over a uniformly bright finite Sun, which
includes geometrical focusing and both images across the shadow axis.
This yields dim, spatially varying red illumination inside Earth's umbra,
rather than a totality-triggered tint or an artificial brightness floor.

ResourceSystem workers compute and pack the profiles. The renderer uses
geometric visibility until a profile is ready, then uploads the packed row
to an RGBA32F atlas. All views of a display use the same set of ready profiles.
The atlas reserves fragment texture unit 15;
ordinary surface samplers occupy units 0-8. Profile coordinates are radial in
the receiver's shadow plane. The alpha channel stores each sample's distance
from the axis in kilometers. Small stellar disks use extra samples near the
limb contacts, through bending and extinction gradients and, when focused, near
the axis. Profiles use unrounded geometry. The cache reuses a row only when
the projected stellar radius changes by at most 1/4096 of its value and the grazing ray
moves by at most 1/512 of that radius or the radial float precision, whichever
is larger. A worker starts refreshing the profile halfway to either limit.
If the geometry changes faster than a worker can finish, the renderer falls
back to geometric visibility. Both paths use the axial distance to the receiver center as their
reference. Geometric shadows also adjust the projected stellar radius for
each fragment's depth, so the umbral apex can lie inside a planet.
The profile extends to the
farther of the atmospheric edge and the crossed grazing ray, plus the projected
stellar radius. Outside that range the shader returns unit transmission.
It interpolates adjacent texels explicitly for portability on OpenGL ES.
Surface diffuse/specular illumination and atmospheric scattering samples
use the same RGB visibility.

## Scope and limitations

This is a clear, spherically symmetric atmosphere and a distant, uniformly bright
source approximation. It does not model solar limb darkening, Earth's
oblateness, topography, clouds around the terrestrial limb, volcanic aerosols,
an altitude-dependent ozone layer or multiple atmospheric scattering.
Transport is RGB rather than spectral, and refraction is achromatic.
Atmospheric ducting profiles are rejected with an error.
It is not a prediction of the brightness of a particular historical eclipse.
The atmospheric profile is evaluated at the receiver-center distance, not
recomputed for every lunar surface altitude. It assumes rays have exited the
atmosphere. Receivers inside the modeled shell use geometric visibility.

Linear scene rendering gives the correct RGB attenuation. Legacy gamma-space
lighting uses a compatibility gamma approximation. Keep artificial ambient
light at zero when judging eclipse brightness. Totality is thousands of times
dimmer than an uneclipsed Moon: use an explicitly increased exposure to inspect
its color, rather than brightening the physical illumination.

Automatic camera exposure is independent of tone mapping. It meters physical
scene light, including eclipse attenuation, while excluding annotations,
decorative glow and bloom. At +0 EV the automatic exposure target is capped
at 32 times the reference exposure. Exposure compensation shifts this limit
by the selected number of stops; the physical sensor range adapts independently.
The Moon's size in the view and other visible light sources affect the metered
exposure. Automatic captures should be distinguished from fixed-exposure
comparisons and manually brightened inspection captures.

The calibrated renderer already shares a radiometric reference across point
stars, resolved surfaces, atmospheric scattering and deep-sky light. Eclipse
transmission attenuates that existing light budget; it does not introduce a
separate star multiplier, normalize surface lighting or change the camera's
exposure policy. Legacy non-sRGB rendering retains its compatibility behavior.

See [Mallama, *Lunar Eclipse Phenomena: Modeled and Explained*](https://arxiv.org/abs/2112.08966)
for the roles of refraction, absorption and focusing in lunar eclipses.

## Validation

The normal unit target covers finite-disk contacts, annularity, small sources,
shadow indexing across lights, atmospheric reddening, ray-energy conservation
and SSC overrides. Run `ctest --test-dir build --output-on-failure`.

On macOS desktop OpenGL, build the optional GPU checks with
`cmake --build build --target eclipse-rendercheck`, then run
`build/test/integration/eclipse-rendercheck` from the repository root.
They compare shader attenuation with the numerical model, exercise RGB atlas
rows across lights and verify surface and atmosphere shader combinations.
