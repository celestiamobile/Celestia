# Software shadow rays on WebGPU

This example rasterizes the probe and traces shadow rays in the fragment
shader. One ray targets the Sun's center; 16 or 256 sample its disc. The
panel farther from the hull should cast a softer shadow.

From the repository root, generate shaders for a **private** Dawn runtime:

```sh
python3 examples/webgpu-soft-shadows/prepare.py /path/to/runtime/shaders --rays 16
```

The output directory must not already exist. Load `fixture` as an extra
catalog directory, disable shadow maps (`setShadowMapSize(0)`), enable
spacecraft and select `Sol/SoftProbe`. Only use these shaders for this
scene: every lit surface using the replaced call tests the same six opaque
triangles in normalized probe space, without an acceleration structure.

For the comparison view use JD 2460980.5, eye (27, 0, 25) km in the probe's
model frame looking at its center, vertical FOV 0.55 radians, 1024x768,
1x MSAA, manual exposure 1.5e-6 and no bloom. For the PCSS control use
the unmodified branch shaders and a 2048 shadow map.
