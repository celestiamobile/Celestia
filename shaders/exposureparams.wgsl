// SPDX-License-Identifier: GPL-2.0-or-later
struct ExposureParams {
    cameraEV: f32,
    whiteRadiance: f32,
    maxEV: f32,
    middleGray: f32,
    radiancePerNit: f32,
    compensationEV: f32,
    pointArea: f32,
    weightedTotal: f32,
}
@group(0) @binding(0) var tex: texture_2d<f32>;
@group(0) @binding(1) var<uniform> p: ExposureParams;
