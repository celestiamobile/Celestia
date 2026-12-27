#!/usr/bin/env python3
#
# Copyright (C) 2023-present, Celestia Development Team
#
# This program is free software; you can redistribute it and/or
# modify it under the terms of the GNU General Public License
# as published by the Free Software Foundation; either version 2
# of the License, or (at your option) any later version.

from enum import Enum
from math import copysign, sin, cos, pi

SmallCircleCount = 10
LargeCircleCount = 60

def FillCircleValues(size):
    i = 0
    ary=[]
    while i < size:
        angle = 2.0 * pi * i / size
        ary.append(cos(angle))
        ary.append(sin(angle))
        i+=1
    return ary

def TriangulateFan(vertices):
    result = []
    for i in range(2, len(vertices) - 2, 2):
        result += vertices[:2] + vertices[i:i+4]
    return result

def RearrangeForLines(ary, count):
    out = []
    i = 0
    while i < count:
        j = i * 2
        out.append(ary[j])
        out.append(ary[j+1])
        k = ((i + 1) % count) * 2
        out.append(ary[k])
        out.append(ary[k+1])
        i+=1
    return out

### Markers drawn with triangles

class FilledMarkers(Enum):
    FilledSquare = 0
    RightArrow = 1
    LeftArrow = 2
    UpArrow = 3
    DownArrow = 4
    SelPointer = 5
    Crosshair = 6
    Disk = 7
    LargeDisk = 8

filledMarkers = [
    TriangulateFan([
        -1.0,     -1.0,
         1.0,     -1.0,
         1.0,      1.0,
        -1.0,      1.0
    ]),
    [
        -3.0,  1.0/3.0,
        -3.0, -1.0/3.0,
        -2.0, -1.0/4.0,
        -2.0, -1.0/4.0,
        -2.0,  1.0/4.0,
        -3.0,  1.0/3.0,
        -2.0,  2.0/3.0,
        -2.0, -2.0/3.0,
        -1.0,      0.0
    ],
    [
         3.0, -1.0/3.0,
         3.0,  1.0/3.0,
         2.0,  1.0/4.0,
         2.0,  1.0/4.0,
         2.0, -1.0/4.0,
         3.0, -1.0/3.0,
         2.0, -2.0/3.0,
         2.0,  2.0/3.0,
         1.0,      0.0
    ],
    [
        -1.0/3.0, -3.0,
         1.0/3.0, -3.0,
         1.0/4.0, -2.0,
         1.0/4.0, -2.0,
        -1.0/4.0, -2.0,
        -1.0/3.0, -3.0,
        -2.0/3.0, -2.0,
         2.0/3.0, -2.0,
         0.0,     -1.0
    ],
    [
         1.0/3.0,  3.0,
        -1.0/3.0,  3.0,
        -1.0/4.0,  2.0,
        -1.0/4.0,  2.0,
         1.0/4.0,  2.0,
         1.0/3.0,  3.0,
         2.0/3.0,  2.0,
        -2.0/3.0,  2.0,
         0.0,      1.0
    ],
    [
         0.0,      0.0,
       -20.0,      6.0,
       -20.0,     -6.0
    ],
    [
         0.0,      0.0,
         1.0,     -1.0,
         1.0,      1.0
    ]
]

smallCircle = FillCircleValues(SmallCircleCount)
largeCircle = FillCircleValues(LargeCircleCount)

print("// This is a generated code, don't edit it manually.")
print("// This file is in public domain.")

offsets = []
counts = []
result = []

filledMarkers.extend([TriangulateFan(smallCircle), TriangulateFan(largeCircle)])

# At a horizontal pixel-center tie, move along the adjacent edge in whole
# raster subpixels. The arrow shaft has slope 12, the head has slope 3/2.
def EdgeBias(symbol, x, y):
    if symbol == FilledMarkers.FilledSquare:
        return 0, 1
    if symbol in (FilledMarkers.UpArrow, FilledMarkers.DownArrow) and abs(y) >= 2:
        direction = int(copysign(1, x * y))
        return (2 * direction, 3) if abs(x) > 0.5 else (direction, 12)
    if symbol == FilledMarkers.Disk and abs(y) > 0.9:
        return 0, 1
    return 0, 0

offset = 0
for m in filledMarkers:
    offsets.append(offset)
    count = len(m) // 2
    counts.append(count)
    offset += count
    result += m

print("\n// Filled Markers\n")
print("constexpr std::array<float, {}> FilledMarkersData = {{".format(2 * len(result)))
i = 0
n = 0
while i < len(result):
    if n < len(offsets) and i // 2 == offsets[n]:
        print("    // {}".format(list(FilledMarkers)[n].name))
        n += 1
    x, y = result[i:i+2]
    dx, dy = EdgeBias(FilledMarkers(n - 1), x, y)
    print("    {: f}f, {: f}f, {:2}, {:2}{}".format(x, y, dx, dy, ',' if i < len(result) - 2 else ''))
    i += 2
print("};")

print("\ngpu::VertexObject::Draw\nGetMarkerDraw(MarkerSymbol symbol, float size)")
print("{")
print("    constexpr auto triangles = gpu::VertexObject::Primitive::Triangles;")
print("    switch (symbol)")
print("    {")
for i in FilledMarkers:
    if i not in [FilledMarkers.Disk, FilledMarkers.LargeDisk, FilledMarkers.SelPointer]:
        print("    case MarkerSymbol::{}:".format(i.name))
        instances = 4 if i == FilledMarkers.Crosshair else 1
        print(f"        return {{ triangles, {counts[i.value]}, {offsets[i.value]}, {instances} }};")
print("    case MarkerSymbol::Disk:")
print("        if (size <= 40.0f) // TODO: this should be configurable")
print(f"            return {{ triangles, {counts[FilledMarkers.Disk.value]}, {offsets[FilledMarkers.Disk.value]} }};")
print(f"        return {{ triangles, {counts[FilledMarkers.LargeDisk.value]}, {offsets[FilledMarkers.LargeDisk.value]} }};")
print("    default:")
print("        return {};")
print("    }")
print("}\n")

print("constexpr int SelPointerCount  = {};".format(counts[FilledMarkers.SelPointer.value]))
print("constexpr int SelPointerOffset = {};".format(offsets[FilledMarkers.SelPointer.value]))

### Markers drawn with lines

class HollowMarkers(Enum):
    Square = 0
    Triangle = 1
    Diamond = 2
    Plus = 3
    X = 4
    Circle = 5
    LargeCircle = 6

hollowMarkers = [
    [
        -1.0, -1.0,  1.0, -1.0,
         1.0, -1.0,  1.0,  1.0,
         1.0,  1.0, -1.0,  1.0,
        -1.0,  1.0, -1.0, -1.0
    ],
    [
        0.0,  1.0,  1.0, -1.0,
        1.0, -1.0, -1.0, -1.0,
       -1.0, -1.0,  0.0,  1.0
    ],
    [
         0.0,  1.0,  1.0,  0.0,
         1.0,  0.0,  0.0, -1.0,
         0.0, -1.0, -1.0,  0.0,
        -1.0,  0.0,  0.0,  1.0
    ],
    [
         0.0,  1.0,  0.0, -1.0,
         1.0,  0.0, -1.0,  0.0
    ],
    [
        -1.0, -1.0,  1.0,  1.0,
         1.0, -1.0, -1.0,  1.0
    ]
]

offsets = []
counts = []
result = []

offset = 0
for m in hollowMarkers:
    offsets.append(offset)
    count = len(m) // 2
    counts.append(count)
    offset += count
    result += m

smallCircle = RearrangeForLines(smallCircle, SmallCircleCount)
largeCircle = RearrangeForLines(largeCircle, LargeCircleCount)

offsets.append(offset)
counts.append(SmallCircleCount*2) # Number of vertices = number of lines * 2
offset += SmallCircleCount*2
result += smallCircle

offsets.append(offset)
counts.append(LargeCircleCount*2)
offset += LargeCircleCount*2
result += largeCircle

print("\n// Hollow Markers\n")
print("constexpr std::array<float, {}> HollowMarkersData = {{".format(len(result)))
i = 0
n = 0
while i < len(result):
    if n < len(offsets) and i // 2 == offsets[n]:
        print("    // {}".format(list(HollowMarkers)[n].name))
        n += 1
    print("    {: f}f, {: f}f{}".format(result[i], result[i+1], ',' if i < len(result) - 2 else ''))
    i += 2
print("};")

print("\nvoid\nRenderHollowMarker(LineRenderer &lr, MarkerSymbol symbol, float size, const Color &color, const Matrices &m)")
print("{")
print("    lr.prerender();")
print("    switch (symbol)")
print("    {")
for i in HollowMarkers:
    if i.name != 'Circle' and i.name != 'LargeCircle':
        print("    case MarkerSymbol::{}:".format(i.name))
        print("        lr.render(m, color, {}, {});".format(counts[i.value], offsets[i.value]))
        print("        break;")
print("    case MarkerSymbol::Circle:")
print("        if (size <= 40.0f) // TODO: this should be configurable")
print("            lr.render(m, color, {}, {});".format(counts[HollowMarkers.Circle.value], offsets[HollowMarkers.Circle.value]))
print("        else")
print("            lr.render(m, color, {}, {});".format(counts[HollowMarkers.LargeCircle.value], offsets[HollowMarkers.LargeCircle.value]))
print("        break;")
print("    default:")
print("        break;")
print("    }")
print("    lr.finish();")
print("}")
