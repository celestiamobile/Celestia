# Automatic-exposure regression captures

`auto-exposure-scenes.json` records the scene URLs, rendering settings, Sun-distance
matrix and adaptation-history sequences. Run the entire matrix in both
`PointSpreadFunction` and `FuzzyPointStars` modes.

## Captures

- Capture all 11 named views, with simulation time frozen at each URL timestamp.
- Capture both recorded Earth/Sun/starfield history sequences without resetting
  adaptation between views.
- Center the Sun along the normalized recorded direction in the Universal frame.
  Capture all 25 recorded distances with bloom strength 0.2, followed by the reverse
  sequence. Clear the selection and stop observer motion.
- Repeat the 1.6 and 0.8 AU Sun views with automatic exposure disabled and fixed
  exposure `3.40129951e-8`. These controls distinguish exposure changes from the
  bloom kernel's screen-space response.

Use the reference 2048x1536 framebuffer, 192 DPI and 4x MSAA. Allow 12 seconds per
view, including transitions, and check exposure drift over the last two seconds.
Save the final composed sRGB image as lossless PNG without exposure normalization;
record scene HDR and bloom luminance separately from the screenshot.

Keep the screenshots in separate `psf` and `fuzzy` directories, with logs, the
actual captured URLs, exposure history, final exposure, settled drift, and bloom
measurements. The complete matrix contains 48 captures per style: 11 scenes,
6 history views, 25 Sun distances, 4 reverse distances and 2 fixed-exposure controls.

## Checks

The JSON records each named scene's purpose. In particular, check that daylight
sky and Earth retain detail, night and Sun-free starfields recover, and a visible
Sun near 1 AU suppresses faint stars. Compare both history directions to distinguish
settled behavior from adaptation lag.

Automatic exposure can reach 65536x (+16 EV) for faint diffuse scenes such as
galaxies. This is a camera exposure range, not a change to catalog luminosity.
Bright scenes still meter downward, with the physical sensor range adjusted
independently when highlights clip.

Subject coverage fades smoothly to zero for very faint physical-meter samples
(`smoothstep(0, 0.001, luminance)`), while retaining their light in the energy
sum. The independent physical sensor range makes this a relative scene
threshold, not a display-exposure threshold. This prevents negligible diffuse
tails from counting as a fully occupied sky and driving excessive exposure.
Samples at or above 0.001 retain full coverage, including bright sparse
subjects near the highlight-rejection boundary.

For centered-Sun views, verify geometry, finite luminance and stable exposure.
Check the former 1.6-to-0.8 AU bloom inversion and the 0.095-to-0.094 AU percentile
boundary. Do not require constant brightness at offsets measured in solar radii:
the bloom kernel has a fixed screen-space scale. Exposure fixes intentionally
change affected images; a regression comparison is not a requirement for
pixel-identical output.

## Production-shader GPU tests

### Galaxy light

The calibrated sRGB galaxy path replaces emitter billboards with a bounded
emission/extinction model. Ellipticals use a smooth, analytically integrated
three-Gaussian stellar distribution, scaled by the catalog ellipticity. This
is a generic centrally concentrated profile, not a measured Sersic fit.
Lenticulars have an old stellar disk and bulge. Spirals add broad, asymmetrically
perturbed logarithmic arms, branches, optional bars, younger blue populations
and compact qualitative H-II emission. Correlated structure at several scales
varies the arm widths, stellar complexes and offset dust lanes. Exponential
radial profiles and a gradual outer taper avoid a uniformly filled disk edge.
Their thinner, separately modeled dust absorbs and reddens the stellar light.
Irregulars use deterministic three-dimensional clumps with elongated axes.
These are illustrative morphological models, not individual reconstructions.
Custom grayscale templates still supply their own disk light distribution,
except for the bundled Milky Way template described below; a black add-on
template emits no light. Non-sRGB rendering and objects
without a catalog magnitude retain the legacy renderer.

The green emission volume integral is one before extinction. The catalog
luminosity is irradiance at 10 pc multiplied by `(10 pc)^2`. For dusty objects,
the model is normalized to its emergent green light along the catalog viewing
direction, rather than normalizing every camera view. Moving around a galaxy
therefore changes its observed light through genuine model extinction.
Resolved pixels integrate emission and Beer-Lambert absorption together,
using the exact homogeneous-segment solution. Dilution follows from the
pixel solid angle and volume geometry, including interior observers; it is
not another per-frame inverse-square multiplier on surface brightness.
Solid angles support perspective and equidistant fisheye projection.
As with stellar and globular light, values are per 96-DPI logical pixel.
Display exposure and physical-meter exposure saturate independently.
The existing galaxy light-gain control affects the display only.

Small galaxies crossfade to a pixel-integrated Gaussian carrying the total
catalog flux. Fully unresolved galaxies share an instanced draw rather than
issuing a volume draw and uniform updates for every distant object.
Dusty point representations use a lazily cached directional
escape-color table; this is an approximation to the resolved integral, not
a second light budget. Adaptive subpixel integration preserves concentrated
and highly flattened galaxies through that transition. Rays for distant,
highly zoomed views start near the galaxy to avoid floating-point cancellation.
Sampling is deterministic, without animated jitter. The existing `Detail`
control varies the ray-march cap from 64 to 128; omitted samples do not omit
a separately budgeted population of stars.

Built-in disks store 512x512 RGBA16F surface coefficients (2 MiB uploaded,
4 MiB on the CPU): old, young and H-II luminosity columns plus dust optical
depth. Separate normalized exponential vertical profiles and a smooth
Gaussian bulge reconstruct the three-dimensional medium during ray marching.
The bulge has smoothly tapered spherical support extending beyond the thin
disk, rather than sharing its vertical cutoff. Nonuniform ray and reference
quadrature keep samples concentrated near the disk plane within that larger
volume.
This keeps narrow dust and stellar structure out of a coarse 3D voxel grid;
it is not a flat photographic billboard. The CPU reference integrator uses
the same fields and vertical profiles.
Other custom templates retain 96x48x96 RGBA16F volumes (3.375 MiB uploaded);
the irregular volume uses 64x64x64 (2 MiB). Ellipticals need no volume texture. Models are
shared by morphology/custom template and generated lazily. An LRU budget of
96 MiB covers retained float CPU fields and their possible FP16 GPU copies.
The first view of a model or escape-table direction incurs CPU generation
and integration work. The projected box limits rasterization. No separate
reduced-resolution volume framebuffer is allocated.

The bundled `models/MilkyWay.png` template uses a procedural barred, four-arm
disk instead of its old 128x128 drawn spiral in the calibrated path. Old,
young and dusty populations have separate, thinner vertical scales of 600,
200 and 100 ly at the catalog radius of 50000 ly. Its arm positions and bar
are illustrative, not a reconstruction fitted to Milky Way survey data.
Legacy rendering and independently supplied custom templates are unchanged.

When catalog stars are enabled, only the Milky Way's modeled stellar emission
is reduced statistically to approximate the unresolved population. A fixed
representative V=11 completeness limit is combined with two broad Gaussian
luminosity-weight distributions: 90% centered at absolute V=0 and 10% at V=5,
both with a 1.5-magnitude dispersion. The fraction fainter than the limit at
each observer distance remains diffuse. This avoids counting all nearby
stellar light again as a bright foreground veil; H-II emission and dust
remain in the model. This is an illustrative completeness approximation,
not per-star catalog subtraction, a measured luminosity function, or an exact
shared catalog/diffuse light budget. Distant observers recover the full
model luminosity, and disabling catalog stars restores all modeled emission.

Dust currently attenuates **the modeled galaxy's own diffuse emission**.
It does not yet attenuate separately drawn catalog stars, planets, or other
galaxies. No binary dust-depth mask or scene-depth snapshot is introduced.
Scattering, measured stellar populations, resolved procedural star detail,
and high-resolution Milky Way survey volumes remain outside this model.
RGB colors and extinction coefficients are illustrative; catalog green
normalization is not spectral radiative transfer.

The unit tests check luminosity conservation, reference projections,
inclination-dependent extinction/reddening and custom-template structure.
Production-shader GPU tests cover analytical and voxel emission, interior
views, fisheye/perspective rays, large camera distances, subpixel and E7-like
flattening through LOD, low DPI, and independently saturated display/meter
exposure. Native captures should additionally compare full-engine integrated
flux for distant catalog views, custom templates, MSAA, FOV, DPI and detail.

Morphology is guided by the Hubble optical composites of
[M51](https://esahubble.org/images/heic0506a/) and
[M74](https://esahubble.org/images/heic0719a/), including the distinction between
broad stellar arms, offset dust lanes and compact star-forming regions.
These processed, partly H-alpha-enhanced images are qualitative structural
references, not brightness/color calibration data or fitted reconstructions.

Rendering references: [Gaia Sky's volume-rendering discussion](https://tonisagrista.com/blog/2026/galaxy-rendering/),
[Beltoforion's spiral morphology](https://beltoforion.de/en/spiral_galaxy_renderer/),
[Galaxia's rendering experiments](https://dexyfex.com/2016/09/09/galaxy-rendering-revisited/),
[SKIRT's dust radiative-transfer discussion](https://arxiv.org/abs/1410.1629),
and [the upstream morphology requirements](https://github.com/CelestiaProject/Celestia/issues/544).
No third-party implementation or galaxy assets are included.

### Globular-cluster light

In sRGB rendering, globular clusters with a catalog absolute magnitude share a
single V-band light budget between the diffuse King-profile core and procedural
stars. Total luminosity is the catalog irradiance at 10 pc multiplied by
`(10 pc)^2`. Stellar weights come from the squared, packed sprite sizes; their
individual distances supply inverse-square dilution. Stars omitted by detail/LOD
and light hidden by the unresolved-core transition are assigned to the core
instead of disappearing or making the remaining stars brighter.

Floating, normalized profiles preserve faint concentrated cores. Pixel-integrated
bilinear profiles conserve flux across subpixel placement, viewport size and DPI.
Scene values remain irradiance per 96-DPI logical pixel: divide integrated physical
framebuffer values by `(DPI / 96)^2` when comparing with catalog flux and camera
exposure. Additive stellar light is drawn before the diffuse core to reduce FP16
blending loss. Display and physical-meter exposure are applied independently,
before their respective sensor saturation.

Colors retain the existing generic stellar population and use the renderer's
green-channel V-band convention. These are not measured individual cluster stars.
The core uses the cluster-center distance, softened to the tidal radius for
interior observers; this is a finite unresolved-core approximation, not an
interior radiative-transfer solution. Catalog inverse-square total-flux checks
apply to distant views containing the entire cluster, not partially clipped or
interior views. Non-sRGB rendering and objects without a catalog magnitude retain
the legacy appearance and blending.

The GPU regression checks summed core/star light, subpixel placement, fractional
profile mip levels, and independent physical exposure with a saturated display.
Catalog-luminosity unit tests cover inverse-square scaling and invalid/overflowing
inputs. Native full-renderer captures additionally exercise concentration, detail,
distance, field of view, framebuffer resolution, DPI and MSAA.

### Dust-tail scattering

sRGB comet tails use optically thin single scattering of calibrated visual
stellar light, rather than constant emissive brightness. The existing straight
tail is retained as a volume bound. Its radius grows as the square root of
axial distance; a smooth radial/longitudinal density integrates to the specified
dust extinction cross-section. Eight-point quadrature estimates line-of-sight
columns, illumination and a normalized Henyey-Greenstein phase function.
For close sources, quadrature splits at the closest point on the ray and uses
logarithmic distance spacing to resolve steep illumination without raising the
eight-sample order. Distant illumination retains a single linear interval.
The existing tail mesh bounds the integral and uses ordinary surface depth
testing. Entry faces draw outside views; exit faces draw inside views or rays
whose entry is near-clipped, without adding the column twice. No scene-depth
snapshot is allocated or sampled. The existing limitation
with opaque objects embedded inside a tail remains: depth testing its boundary
does not truncate the integrated dust column.

SSC controls (also preserved by `Modify`):

| Property | Default | Meaning / accepted range |
| --- | --- | --- |
| `TailDustCrossSection` | `1000000` | Extinction cross-section at 1 AU, km^2; 0 to 1e12 |
| `TailDustAlbedo` | `0.1` | Single-scattering albedo; 0 to 1 |
| `TailDustAsymmetry` | `0.6` | Phase asymmetry; -0.95 to 0.95, positive is forward scattering |
| `TailActivityExponent` | `2` | Cross-section varies as dominant-source distance in AU raised to minus this exponent; 0 to 8 |

These are reference dust parameters, not measured comet photometry. Set the
cross-section from tail/coma measurements with a stated aperture, phase,
activity and color model. `TailColor` is an sRGB dust-reflectance tint.
Zero cross-section or albedo disables the scattered light.
Activity and column normalization use double precision; unrepresentable derived
columns are reported and rejected rather than uploading infinity or NaN.
Shader products that overflow or underflow before exposure are reevaluated in
log space, separately for display and physical metering. Only the final exposed
values saturate at the FP16 sensor limit; a clipped display does not clip the
independently exposed meter.

The four strongest visual sources illuminate the volume, including their
colors and inverse-square dilution. Activity changes dust content separately
from illumination. Observer dilution results from the angular size, without
another inverse-square factor on resolved radiance. Calibrated photons enter
the existing physical meter before display adaptation. Legacy non-sRGB tails
retain their old shading/fade. This is not an ion-tail fluorescence, sublimation,
multiple-scattering, or orbital dust-dynamics model.

### Authored surface emission

SSC bodies and alternate surfaces accept `NightLuminance` and
`EmissiveLuminance`, finite nonnegative values in cd/m^2. These specify the
reference luminance of a **linear white** texel/material; RGB colors modulate
that reference, rather than being normalized to constant luminance.
Zero disables the corresponding emission.

In sRGB rendering, the reference defaults are 1 cd/m^2 for night maps and
100 cd/m^2 for emissive surfaces and CMOD materials. These are authoring
defaults, **not measured luminances for Earth or arbitrary add-ons**. Override
them when calibrated asset measurements are available:

```text
Modify "Earth" "Sol"
{
    NightLuminance 1
}
```

`EmissiveLuminance` scales both constant CMOD emissive colors and emissive maps,
independently of diffuse color, albedo, incident illumination and the
display-only surface dimming. With `Emissive true`, it also scales the body's
unlit diffuse surface. Generic unlit nebula models use the same default
reference; this does not normalize them to their catalog magnitudes.
Stellar surfaces keep their magnitude-derived normalization.
Emissive bodies' point representations use the same reference-disc luminance,
not reflected sunlight, and crossfade with the resolved surface. Their points
preserve authored linear RGB rather than applying stellar green-channel
normalization or desaturation. As with the
existing stellar/reflected reference surfaces, textures and irregular geometry
are not automatically integrated or average-normalized; sparse night maps and
individual lit-mesh materials do not supply a catalog-level total flux.

The conversion is `L * logicalPixelAngularWidth^2 / 2.54e-6`, where the
denominator is the conventional zero-magnitude illuminance in lux. This is a
photopic approximation to V-band Vega units, not a spectral renderer: exact
cd/m^2-to-V-band conversion depends on the source spectrum. Emission is added
before atmospheric transmission and camera exposure, enters the physical meter,
and never changes surface opacity. Night maps retain their existing
directional day/night switch; it controls where lights are on, not their output.
Legacy non-sRGB rendering retains its old brightness and material behavior.

The GPU tests cover night/emissive textures over a black diffuse texture,
constant CMOD emission, zero/multiple lights, albedo, opacity and independent
visual/physical exposure. The unit test checks integrated emission against
stellar flux as logical pixel size changes.

The optional macOS desktop-OpenGL `autoexposure_gpu` target exercises the actual
meter shaders in an offscreen CGL context: isolated pixels and NPOT edges,
percentile-boundary continuity, clipped HDR recovery and independent display
exposure. It requires a working GPU context, not a simulator. Other platforms
still need runtime validation on their own graphics backends.

For the existing `build-annotations` configuration:

```sh
cmake -S . -B build-annotations -DENABLE_TESTS=ON
cmake --build build-annotations --target autoexposure_gpu unit -j6
ctest --test-dir build-annotations -R '^Automatic exposure GPU/' --output-on-failure
build-annotations/test/unit/unit --test-suite=PSF
```
