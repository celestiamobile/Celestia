# Height maps for ellipsoids

**Terrain** is off by default. Enable it with
`celestia:setrenderflags({ terrain = true })` in CELX to displace the
reference ellipsoid using an SSC surface's height map. For example:

```text
Modify "Earth" "Sol"
{
    HeightMap "relief.png"
    HeightMapMinElevation -4
    HeightMapMaxElevation 10
}
```

Use a north-up equirectangular image matching the surface texture. Prefer an
8-bit grayscale PNG, not a shaded or color-coded relief map. The first decoded
channel is read as linear data: 0 means the minimum elevation, 255 the maximum.
Lengths default to kilometers. Each pole row is averaged to one height.
Choose a tight range: the vertical step is `(max - min) / 255`. If this
approaches the horizontal sample spacing, even smooth hills can develop
visible terraces as the light moves.
`HeightMap ""` removes displacement. An existing normal map still supplies
lighting normals; without one, the renderer estimates slopes from the heights.

**Terrain Shadows** is a separate global setting, off by default. Height-field
and shared terrain/mesh shadows require **Terrain**. The setting also controls
self-shadows on [meshes marked `TerrainMesh true`](#meshes-on-terrain)
even when **Terrain** is off. Turn it on with
`celestia:setrenderflags({ terrainshadows = true })` in CELX. The renderer
ignores `HeightMapShadows` in SSC files.

Height-field shadows use the first light and sample nearby
heights at vertices, not on every fragment. Each shadow ray takes up to 64 height samples plus 6
refinement samples. Each filtered height uses one texture gather or four
texel fetches per map; transition regions can sample both maps. Distant
occluders, sparse detail and polar regions may not cast accurate shadows.
Shadows baked into aerial imagery are not removed.

`cel://` URLs store these settings separately from `rf` and `nrf` in the
optional `arf` bitmask. Terrain (1), Terrain Shadows (2), and Terrain Mesh
(32) are independent. For example, `arf=3` enables terrain and its shadows
without terrain meshes, while `arf=35` enables all three. Celestia omits
`arf` for the default settings. Opening a URL without `arf` preserves
the current settings; an explicit `arf=0` turns all additional flags off.

`GroundAlbedoMap "ground.ctx"` optionally estimates light reflected onto
slopes by nearby terrain. Use a low-resolution equirectangular image or
virtual texture of neighborhood-average diffuse reflectance. RGB channels
are linear (0 to 1), not sRGB. For partial coverage, multiply RGB by
alpha before filtering and saving. Transparent black preserves the original
sky lighting. Use matching longitude edges for edge-clamped global images
and `BaseSplit 0` for virtual maps. Filter across tile boundaries before
splitting the map. Include intermediate virtual texture levels to keep
coarser terrain patches from falling back to an unrelated base color.
Avoid reusing the surface photograph directly, since
it can contain baked shadows. This approximation requires height-derived
normals, but not an atmosphere. Nearby ground reflects direct sunlight;
atmospheric multiple scattering also supplies diffuse sky light when active.
Tiled maps can add draw calls and streaming work. The shader adds one
texture lookup per fragment
and assumes the nearby ground receives unobstructed sunlight. It can
overestimate bounce in deep shadow. `GroundAlbedoMap ""` disables it.
Replacing or clearing `HeightMap` also clears the map unless a replacement
is supplied with the new height map.

For larger data, point `HeightMap` at a standard `.ctx` virtual texture:

```text
VirtualTexture
{
    ImageDirectory "relief"
    BaseSplit 0
    TileSize 256
    TileType "png"
}
```

This example needs `relief/level0/tx_0_0.png` and `relief/level0/tx_1_0.png`.
Each successive level doubles the number of tiles on both axes. Use the same
height scale at all levels and adjacent samples without overlapping borders.
Tiles must decode to uncompressed pixels. Keep level zero complete and at
most 4096 pixels wide, with tiles no larger than 1024 pixels. The base image
must fit the device texture limit.

The renderer keeps the base and streams one 4 by 4 window of finer tiles.
If the selected level fits entirely in that window, the window stays fixed
to the survey. Its geographic bounds are checked against the view frustum
and horizon, allowing for offscreen shadow casters. When looking back after
flying past a survey, its detail remains available unless another level
provides additional terrain near the observer.
When a fixed survey retains finer tiles than would fit in a rolling window,
the renderer completes mesh refinement one level at a time beyond the tile
grid. If the next level exceeds the patch budget, the last complete level
stays in use until the finer level fits with one eighth of the budget free.
As the survey comes into range, the renderer gradually spends the remaining
budget on individual patches over a quarter level of zoom, then phases out
layer ordering over the next quarter level.
When a visible patch in a fixed survey or a parent-backed rolling window
splits, new vertices blend from the parent triangles to the finer surface
over eight draws. Normals and
terrain shadows follow the same transition, including along shared edges.
During a transition the two grids' shadow visibilities crossfade.
With local shadows enabled, at most 32 optional splits start blending per
draw to limit extra shadow traces. Up to 32 merging quartets can also blend
back to their parents if stitching and the remaining draw budget permit it.
When adaptive refinement runs out of room, a displaced split keeps its
priority for up to eight draws before fading out. This lets a neighboring
split finish without briefly coarsening terrain that is still needed.
Larger levels use a rolling window with an observer-centered edge fade.
When the first rolling level has complete parent coverage that fits in one
window, the renderer keeps that parent survey resident. The edge of the
rolling window and missing fine pages blend into the parent instead of
flattening distant relief. The parent uses a separate R8 texture rounded up
to power-of-two tile dimensions (at most 16 MiB). Outside that coverage and
at the poles, heights blend back to the base. If the detail atlas
does not fit the device, only the base is used. The atlas uses 16 times the
square of the tile width in bytes, in addition to the base and pending decodes.
Overlapping windows reuse resident tiles. A replacement that needs multiple
upload frames or blends adjacent fixed survey levels uses a temporary second
atlas (up to 16 MiB extra). When staging is available, height-derived normals
blend across those levels over eight displayed frames. Geometry and shadows
switch immediately to the new survey. A reversal reuses the outgoing survey;
a further adjacent level or a rolling window waits for the blend to finish
so it cannot overwrite either source.
Views sharing a map use one window, preferring the coarsest requested level. A view
outside that window sees parent or base elevations, not an independent detail atlas.
For local surveys, pad the area of interest and taper its outer heights to
the background before downsampling the parent levels. Otherwise the change
to an unrelated base elevation can look like a steep wall.

Displacement is visual only. It does not change picking, navigation,
altitude readouts or collisions. Use power-of-two material tile counts up to
32 by 16 at level zero; unsupported material layouts use the smooth ellipsoid.

## Regional surface add-ons

Use a `SurfaceRegion` item to supply any mix of surface, normal, ground
albedo and height maps for part of a body, instead of replacing its whole
maps with `Modify`. Each add-on can put its own `.ctx` files in
`textures/medres` next to its SSC file. For example, these items can live in separate directories:

```text
SurfaceRegion "Fogo" "Sol/Earth"
{
    HeightMap "fogo-dem.ctx"
    HeightMapMinElevation 0
    HeightMapMaxElevation 0.64
    Texture "fogo-color.ctx"
    NormalMap "fogo-normal.ctx"
    GroundAlbedoMap "fogo-ground.ctx"
}

SurfaceRegion "Borebreen" "Sol/Earth"
{
    HeightMap "dem.ctx"
    HeightMapMinElevation 0
    HeightMapMaxElevation 0.040
}

SurfaceRegion "City photo" "Sol/Earth"
{
    Texture "photo.ctx"
}
```

Each file covers one whole tile on the global equirectangular grid. For
example, with `BaseSplit 1`, `level0/tx_2_0.png` covers 0 to 90 degrees
east and 0 to 90 degrees north. Leave out tiles you do not supply, including
coarse placeholders: even a solid black tile replaces the underlying map.
Prepare borders to match the surrounding map before downsampling. The
renderer does not crop or feather regions. `Bounds` and `BlendWidth` are
not supported and cause the entry to be rejected.

Supply the decoded black and white elevations for each survey. Optional
`ElevationOffset` adds a constant to both (default zero, in kilometers like
the elevation limits). Make sure the resulting heights use the same datum.

Each regional `HeightMap` needs a continuous chain to its own `level0`.
For example, `level2/tx_10_4.png` needs `level1/tx_5_2.png` and
`level0/tx_2_1.png` in the same map. Siblings are optional. A missing
parent excludes its descendants. This check uses filenames; images are
decoded on demand. An unreadable tile falls back to lower layers without
invalidating readable descendants. For a small survey, increase `BaseSplit`
instead of adding coarse placeholder tiles. Regions may use different
`BaseSplit` values; `BaseSplit` plus the directory level cannot exceed 17.
The body's original height map and material maps may still skip levels.

The finest available tile at or below the requested level wins. If two
regions supply the same tile, the later one wins. The winning ground albedo
tile blends with the body's albedo, not with other regions. Celestia processes extras directories in configuration
order and sorts catalog files by path within each directory. Region names
must be unique on each body but do not affect ordering. Outside all surveys
the surface follows the ellipsoid or an existing virtual `HeightMap` loaded
before the regions. A later `Modify` that sets or clears `HeightMap`
replaces the entire composite.

Each region needs at least one of `HeightMap`, `Texture`, `NormalMap` or
`GroundAlbedoMap`. All use `.ctx` virtual textures from `textures/medres`,
and different map kinds can use different tile sizes and levels. If the
body already has a `HeightMap`, it must be virtual at every selectable
resolution, even for a material-only region. Supply elevation limits and
`ElevationOffset` only with a height map. A material-only region preserves
the underlying elevations, or follows the ellipsoid if there are none.

Coverage and load order apply independently to each map. Omitted
maps inherit lower layers. An authored regional normal takes precedence
even if a different region supplies the elevation. Otherwise, regional
heights use derived slopes and the body's normal map lights the surrounding surface. Regional maps
are visible only when terrain rendering is enabled.

Use RGB or RGBA image tiles (PNG or JPEG, up to 2048 pixels per side, base
grid up to 32 by 16, base width up to 65536) for materials. As with ordinary
virtual textures, all visible root tiles can be resident at once, even
from orbit. Use smaller power-of-two images for coarse levels, especially
on large grids: 64 full 2048-pixel RGB roots with mipmaps alone take
about 1 GiB. Missing coarse levels are not generated,
so include them for anything that should be visible from afar. On each body,
use the same declared `TileSize` for all regional maps of a given kind.
For heights, match every resolution of the body's virtual height map if present. Otherwise the
first map of each kind sets the size. The loader logs and skips later maps
of that kind with a different size. `Texture`
supplies sRGB color, leaving the body's specular mask unchanged. A body
without its own texture shows its `Color` around the region, not over it,
unless `BlendTexture` is on. By default alpha in `Texture` and `NormalMap` is ignored;
tile presence alone sets their coverage. `NormalMap` supplies tangent space
normals with positive Z. `GroundAlbedoMap` uses linear, premultiplied
reflectance as described above and, as for whole-body maps, only affects
slopes derived from elevations, not authored normals. Material pages stream
directly from the selected virtual texture without a separate draw pass per
region.

For experimental OpenGL water shading, set `LandMaskInAlpha true` inside
`SurfaceRegion` and supply straight RGBA color tiles. Alpha is land coverage:
255 for land, 0 for water, and intermediate values along shorelines. Keep the
water's base color in RGB even at zero alpha. RGB tiles remain land. The
mask does not change the opacity of the planet. With atmospheric multiple
scattering enabled, water reflects the sky and sunlight, not nearby geometry.
Ripple scale is tuned for Earth. WebGPU uses the ordinary color map.

When all seven ordinary surface texture slots are needed, cloud shadows
take priority over the body's ground albedo. If a ring shadow also uses
the last regional slot, regional ground albedo is omitted for that draw.

All regions share the terrain mesh and streaming windows. The loader
combines elevations before filtering, over a range spanning zero and all
accepted elevations. Keep ranges tight. Slope filtering and shadow bias use
the coarsest height step across the body to avoid seams between patches.
Surveys with very different elevation ranges can therefore lose fine
lighting detail. Samples take one byte for a single
height map and two bytes when several are combined. The shared base
needs two bytes when it contains relief from a survey whose range does not
start or end at zero, or when one byte cannot represent zero exactly. Pages
have at most 1024 samples per side (16 or 32 MiB per full atlas). The shared
base is at most 4096 by 2048 (8 or 16 MiB). Adding distant surveys does not
allocate additional GPU atlases. A compact detail window can keep one
coarser level underneath it. The renderer does not
generate missing parents from finer tiles.
When the fallback atlas is needed for those underlying heights, normals
switch with the geometry instead of crossfading. A compact parent smaller
than the rolling atlas may need reloading when it becomes the detail level.

## Meshes on terrain

**Terrain Mesh** is on by default, even when **Terrain** is off. Use
`celestia:setrenderflags({ terrainmesh = false })` to hide models marked
`TerrainMesh true` without hiding ordinary models or the height field.
Hidden terrain meshes cannot be picked and do not cast shadows.

Opt a mesh into local terrain/mesh shadows with `TerrainMesh true`. Keep it
as a direct child of the terrain body, for example:

```text
"Survey mesh" "Sol/Earth"
{
    Class "SurfaceFeature"
    Mesh "survey.cmod"
    NormalizeMesh false
    MeshScale 0.001
    Radius 0.05
    TerrainMesh true
    LongLat [ -24.36575 14.9316 0.28 ]
    BodyFrame { BodyFixed { Center "Sol/Earth" } }
    FixedRotation { Inclination 0 AscendingNode 0 MeridianAngle 0 }
}
```

Here the mesh vertices are in meters; `MeshScale 0.001` converts them to
kilometers. Set `Radius` to bound the scaled model. Supply the rotation
appropriate to the model's axes; the flag does not rotate or drape it.
Existing body-fixed `FixedPosition` placements also work unchanged.

With `TerrainMesh true`, `LongLat` uses the terrain image's longitude/latitude
and the parent's ellipsoid, rather than the legacy spherical datum. Its
altitude is in kilometers above that reference ellipsoid. Supply the DEM
height plus the model-origin offset: terrain is not sampled automatically,
and mesh vertices are not clamped to the surface. Include any elevation
offset applied when generating the height map. Without the flag, existing
`LongLat` behavior is unchanged.
When switching the datum with `Modify`, repeat `LongLat` (or replace the
timeline) so that the elevation is explicit in the new datum. A flag-only
change is rejected for an existing `LongLat` orbit, but works for `FixedPosition`.

Meshes marked `TerrainMesh true` require **Terrain Shadows** and a nonzero
`ShadowMapSize` even for conventional self-shadows. Ordinary models are
independent of **Terrain Shadows**.

For shared terrain/mesh shadows, enable **Terrain**, **Terrain Shadows**, and a nonzero `ShadowMapSize`
(for example 1024 or 2048). Frontends that do not apply this configuration
setting must call `Renderer::setShadowMapSize`. On both OpenGL and Dawn
(WebGPU), the shared pass casts terrain
onto meshes, meshes onto terrain, and meshes onto other opted-in meshes.
Ambient and emissive light are not shadowed. Terrain retains its height-field
self-shadow trace; its depth-map receiver uses only mesh casters, avoiding
acne from independently refined terrain triangles.

This is a local first-light shadow map, not planet-wide shadow coverage or
streamed survey-mesh LOD. It gathers opted-in, extant children within 64 km
of the observer, including offscreen casters. The Sun-view map fits meshes
within twice the nearest eligible mesh's observer distance (minimum 500 m,
maximum 64 km). More distant casters can still project into that volume
without lowering its resolution. Fragments outside it remain lit by this map;
distant terrain casters are not guaranteed. Hidden bodies do not cast.
Children without a mesh neither cast nor receive these shadows.
In perspective views, the map read by meshes is magnified up to 16 times onto
the visible parts of nearby meshes. The gain is largest for close or downward
views and small when meshes stretch toward the horizon. A second map beside it
adds up to 8 times more detail to the closest visible meshes, fading into the
first at its border. It doubles the width of the mesh receiver texture and is
omitted when that exceeds the texture size limit. Terrain receivers keep the
full map.
Depth and visible terrain use the same height sampling but independent LOD
histories. glTF alpha masks and single-sided sheets use the existing mesh
depth path; alpha-blended glTF primitives do not cast opaque shadows.
Visible camera height requests take precedence over shadow-frustum requests.
Fixed meshes in a compact site share the map even beyond the local gathering
distance. Other meshes beyond it retain conventional self-shadows.
Fisheye views use the shared map at full mesh detail, without magnification.
When mesh LOD is enabled, each local mesh uses one reduction for both its shadow
and its visible surface, with an error within one screen pixel and one shadow texel.
Meshes do not replace the terrain below them or change collision/picking.

## Design references

- [Lindstrom et al., 1996](https://doi.org/10.1145/237170.237217):
  screen-space terrain refinement. Here curvature and elevation range drive
  a priority queue under a patch budget, not a guaranteed pixel error bound.
- [De Boer, 2000, Fig. 5](https://flipcode.com/articles/article_geomipmaps.pdf):
  match coarse edges by omitting intermediate fine vertices. Our 2:1
  quadtree collapses those vertices in the shader.
- [Asirvatham and Hoppe, GPU Gems 2, Ch. 2](https://hhoppe.com/proj/gpugcm/):
  vertex texture displacement and moving windows. We use a single rolling
  detail atlas above a resident base rather than nested clipmap meshes.
- [Three.js LOD](https://threejs.org/docs/pages/LOD.html): hysteresis to
  avoid repeated switches at a boundary. Our height window uses a margin
  of 0.05 levels on either side. At the patch limit, previous detail splits
  get a half-level priority advantage without changing the refinement
  threshold or the budget. Both margins are local tuning choices.
- [Driscoll and Braun, sec. 5.5](https://fncbook.com/fd-converge/):
  finite differences amplify sample errors as spacing shrinks. For a
  height increment `q`, rounding can change a centered slope by `q/(2h)`.
  We aim for `h >= 2q` when estimating normals, trading some fine detail
  for less banding without changing the geometry.
- [Assarsson and Moller, 2000](https://www.cse.chalmers.se/~uffe/vfc.pdf):
  frustum plane tests. Our bound is a radial segment expanded by the patch
  footprint; its extent along a unit plane normal is the footprint radius
  plus the absolute projection of the half-segment. We include both base and
  detail heights. A patch wholly inside a page can use its local extrema;
  patches whose bilinear filter can cross a page edge use the window extrema.
- [Snyder and Nowrouzezahrai, 2008](https://diglib.eg.org/items/7d246dc1-abe0-4737-a76f-82d2b6ced880):
  horizon angles from height differences. Our shadow is a bounded search
  along one light direction, not their multi-resolution lighting integral.
