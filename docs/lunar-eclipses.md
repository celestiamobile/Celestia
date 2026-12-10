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

The existing RGB `Rayleigh`, `Absorption`, `Mie`, `RayleighScaleHeight` and
`MieScaleHeight` describe extinction. Both scattering scale heights must be
finite and positive. Absorption follows the Rayleigh density profile.
No atmosphere is assumed to be terrestrial merely because it has a sky color.

The model integrates rays through a spherical exponential refractive index,
`n(r) = 1 + Refractivity * exp(-(r - R) / RefractionScaleHeight)`.
The invariant `n(r) * r * sin(zenith)` determines each ray's impact parameter.
Numerical integration gives bending and RGB optical depth along the curved ray.
Incident ray annuli are integrated over a uniformly bright finite Sun, which
includes geometrical focusing and both images across the shadow axis.
This yields dim, spatially varying red illumination inside Earth's umbra,
rather than a totality-triggered tint or an artificial brightness floor.

Profiles are cached on the CPU and uploaded to an RGB half-float atlas, shared
by all samples of an eclipse. The atlas reserves fragment texture unit 15;
ordinary surface samplers occupy units 0-8. Profile coordinates are radial in
the receiver's shadow plane. The same RGB visibility is used for surface
diffuse/specular illumination and atmospheric scattering samples.

## Scope and limitations

This is a clear, spherically symmetric atmosphere and a distant, uniformly bright
source approximation. It does not model solar limb darkening, Earth's
oblateness, topography, clouds around the terrestrial limb, volcanic aerosols,
an altitude-dependent ozone layer or multiple atmospheric scattering.
Transport is RGB rather than spectral, and refraction is achromatic.
Atmospheric ducting profiles are rejected with an error.
It is not a prediction of the brightness of a particular historical eclipse.
The atmospheric profile is evaluated at the receiver-center distance, not
recomputed for every lunar surface altitude.

Linear scene rendering gives the correct RGB attenuation. Legacy gamma-space
lighting uses a compatibility gamma approximation. Keep artificial ambient
light at zero when judging eclipse brightness. Totality is thousands of times
dimmer than an uneclipsed Moon: use an explicitly increased exposure to inspect
its color, rather than brightening the physical illumination.

Automatic camera exposure is independent of tone mapping. It meters physical
scene light, including eclipse attenuation, while excluding annotations,
decorative glow and bloom. The per-view camera exposure can increase to 65,536
times for faint scenes; the physical sensor range adapts independently.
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
