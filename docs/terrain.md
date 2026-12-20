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

**Terrain Shadows** is a separate global setting, off by default. It only
takes effect when Terrain is enabled. Turn it on with
`celestia:setrenderflags({ terrainshadows = true })` in CELX. The renderer
ignores `HeightMapShadows` in SSC files.

These experimental local shadows use the first light and sample nearby
heights at vertices, not on every fragment. Each shadow ray takes up to 64 height samples plus 6
refinement samples. Each filtered height uses one texture gather or four
texel fetches per map; transition regions can sample both maps. Distant
occluders, sparse detail and polar regions may not cast accurate shadows.
Shadows baked into aerial imagery are not removed.

`cel://` URLs store these settings separately from `rf` and `nrf` in the
optional `arf` bitmask: Terrain (1), Terrain Shadows (2), Volumetric Galaxies
(4). For example, `arf=3` enables terrain and its shadows. Celestia omits
`arf` when all three settings are off. Opening a URL without `arf` preserves
the current settings; an explicit `arf=0` turns all three off.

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
