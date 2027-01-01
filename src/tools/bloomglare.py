"""Bake the hexagonal aperture diffraction lookup (NumPy and Pillow, offline only)."""

from pathlib import Path

import numpy as np
from PIL import Image


def bake():
    # Fraunhofer diffraction: the power spectrum of the aperture, not the scene.
    y, x = np.ogrid[-1024:1024, -1024:1024]
    # Three pairs of parallel edges give six rays, one pair vertical.
    aperture = np.ones((2048, 2048), dtype=bool)
    for angle in np.deg2rad([30, 90, 150]):
        aperture &= np.abs(x * np.cos(angle) + y * np.sin(angle)) < 800
    power = np.abs(np.fft.fftshift(np.fft.fft2(aperture))) ** 2
    power /= power.max()

    # Reuse the same spectrum at wavelength-dependent scales. Approximate the
    # three sensor bands with overlapping Gaussian response curves.
    y, x = np.mgrid[-128:129, -128:129]
    rgb = np.zeros((*x.shape, 3))
    for wavelength in range(380, 781, 5):
        u, v = 1024 + x * (550 / wavelength), 1024 + y * (550 / wavelength)
        i, j = u.astype(int), v.astype(int)
        du, dv = u - i, v - j
        row = (1 - du) * power[j, i] + du * power[j, i + 1]
        next_row = (1 - du) * power[j + 1, i] + du * power[j + 1, i + 1]
        response = np.exp(-0.5 * ((wavelength - np.array([610, 545, 460])) / 42) ** 2)
        rgb += ((1 - dv) * row + dv * next_row)[..., None] * response
    rgb /= rgb.sum(axis=(0, 1))

    # Bloom already supplies the core. Limit it and taper the rays at the boundary.
    fade = np.clip((128 - np.hypot(x, y)) / 32, 0, 1)
    rgb = np.minimum(rgb * 30000, 1) * fade[..., None] ** 2
    return Image.fromarray(np.rint(rgb ** 0.25 * 255).astype(np.uint8)).convert("RGBA")


if __name__ == "__main__":
    bake().save(Path(__file__).resolve().parents[2] / "effects" / "bloomglare.png")
