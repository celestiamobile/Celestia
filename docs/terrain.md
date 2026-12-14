# Height maps for ellipsoids

An SSC surface can displace the reference ellipsoid radially. For example:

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
`HeightMap ""` removes displacement. An existing normal map still supplies
lighting normals; without one, the renderer estimates slopes from the heights.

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

The renderer keeps the base and streams one observer-centered 4 by 4 window
of finer tiles. A missing local level can fall back to a coarser one. Missing
pages, the window edges and the poles blend back to the base. If the atlas
does not fit the device, only the base is used. The atlas uses 16 times the
square of the tile width in bytes, in addition to the base and pending decodes.

Displacement is visual only. It does not change picking, navigation,
altitude readouts or collisions. Use power-of-two material tile counts up to
32 by 16 at level zero; unsupported material layouts use the smooth ellipsoid.
