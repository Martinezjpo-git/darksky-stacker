"""Simulated night skies for training: the picture a stack would give, and what it would be without stars or noise.

Everything is made from random numbers, so the trained network carries nobody else's pictures or licence.
Values are linear light, 1 = burnt out.
"""
import cv2
import numpy as np

cv2.setNumThreads(1)


def _fractal(rng, size, first, last, fall):
    out = np.zeros((size, size), np.float32)
    amp = 1.0
    for octave in range(first, last):
        n = 2 ** octave + 3
        grid = rng.standard_normal((n, n)).astype(np.float32)
        ox, oy = rng.uniform(0, 1, 2)
        k = (n - 3) / size
        out += amp * cv2.warpAffine(grid, np.float32([[k, 0, ox + .5], [0, k, oy + .5]]), (size, size),
                                    flags=cv2.INTER_CUBIC | cv2.WARP_INVERSE_MAP, borderMode=cv2.BORDER_REFLECT)
        amp *= fall
    return out / (out.std() + 1e-6)


def make_sky(rng, size=768):
    """Linear RGB without stars, in units where the sky background is about 1."""
    warp = _fractal(rng, size, 1, 6, .55)
    base = _fractal(rng, size, 1, 8, rng.uniform(.4, .75))
    sky = np.ones((size, size, 3), np.float32) * rng.uniform(.96, 1.04, 3).astype(np.float32)
    # Milky Way or broad nebula, with dark dust in front
    glow = np.clip(base * .5 + .5 + .3 * warp, 0, None) ** rng.uniform(1, 2.2)
    dust = 1 / (1 + np.exp(-(_fractal(rng, size, 2, 9, rng.uniform(.5, .8)) + rng.uniform(-1, 1)) * rng.uniform(1, 5)))
    sky += (rng.uniform(0, 2.5) * glow * (1 - rng.uniform(.2, 1) * dust))[..., None] * rng.uniform(.6, 1.3, 3).astype(np.float32)
    # Filaments: the zero lines of smooth noise, thin and bright. Easily mistaken for rows of stars.
    for _ in range(rng.integers(0, 4)):
        field = _fractal(rng, size, rng.integers(1, 4), rng.integers(5, 8), rng.uniform(.35, .6))
        gy, gx = np.gradient(field)
        width = rng.uniform(.8, 6)
        line = np.exp(-.5 * (field / (np.hypot(gx, gy) * width + 1e-5)) ** 2)
        where = np.clip(_fractal(rng, size, 1, 5, .5) + rng.uniform(-.5, .5), 0, 1.5)
        where *= np.exp(rng.uniform(0, .8) * _fractal(rng, size, 4, 9, .8))  # clumpy, as gas is
        hue = rng.uniform(.1, 1.2, 3)
        hue[rng.integers(0, 3)] += .8
        sky += (np.exp(rng.uniform(np.log(.2), np.log(12))) * line * where)[..., None] * hue.astype(np.float32)
    # Compact things that are not stars: knots, small galaxies, bright nebula cores
    yy, xx = np.mgrid[0:size, 0:size].astype(np.float32)
    for _ in range(rng.integers(0, 7)):
        cx, cy = rng.uniform(0, size, 2)
        r, q, a = np.exp(rng.uniform(np.log(5), np.log(60))), rng.uniform(.3, 1), rng.uniform(0, np.pi)
        u = (xx - cx) * np.cos(a) + (yy - cy) * np.sin(a)
        v = ((yy - cy) * np.cos(a) - (xx - cx) * np.sin(a)) / q
        d = np.sqrt(u * u + v * v) / r
        shape = np.exp(-d * 1.7) if rng.random() < .4 else np.exp(-.5 * d * d)
        shape = shape * np.clip(1 + rng.uniform(0, .6) * dust * 2 - .4, .1, 2)
        sky += (np.exp(rng.uniform(np.log(.3), np.log(25))) * shape)[..., None] * rng.uniform(.3, 1.3, 3).astype(np.float32)
    if rng.random() < .3:  # land with a hard edge
        ridge = size * rng.uniform(.3, 1) + 60 * np.cumsum(rng.standard_normal(size)) / np.sqrt(size) * rng.uniform(.3, 3)
        edge = np.clip(yy - cv2.GaussianBlur(ridge.astype(np.float32)[None], (0, 0), rng.uniform(.8, 8))[0][None], 0, 1)
        land = np.exp(.8 * _fractal(rng, size, 3, 9, .85)) * np.exp(rng.uniform(np.log(.02), np.log(1.5)))
        sky = sky * (1 - edge[..., None]) + (land * edge)[..., None] * rng.uniform(.6, 1.2, 3).astype(np.float32)
    return np.maximum(sky, 0).astype(np.float32)


def _psf(rng):
    """A star's shape: soft or sharp core, sometimes trailed, with halo and spikes. Peak 1."""
    half = 28
    y, x = np.mgrid[-half:half + 1, -half:half + 1].astype(np.float32)
    fwhm = np.exp(rng.uniform(np.log(1.3), np.log(6.5)))
    a, q = rng.uniform(0, np.pi), rng.uniform(1, 1.25)
    u, v = (x * np.cos(a) + y * np.sin(a)) / q, y * np.cos(a) - x * np.sin(a)
    beta = rng.uniform(2, 5)
    alpha = fwhm / 2 / np.sqrt(2 ** (1 / beta) - 1)
    r2 = u * u + v * v
    k = (1 + r2 / alpha ** 2) ** -beta
    if rng.random() < .25:  # trailing or slightly misaligned frames
        n = int(rng.uniform(1, 2.2) * fwhm) | 1
        line = np.zeros((2 * n + 1, 2 * n + 1), np.float32)
        t = rng.uniform(0, np.pi)
        cv2.line(line, (int(n - n * .5 * np.cos(t)), int(n - n * .5 * np.sin(t))), (int(n + n * .5 * np.cos(t)), int(n + n * .5 * np.sin(t))), 1, 1, cv2.LINE_AA)
        k = cv2.filter2D(k, -1, line / line.sum())
        k /= k.max()
    halo = rng.uniform(0, .04) * np.exp(-np.sqrt(r2) / rng.uniform(3, 11)) + rng.uniform(0, .003) * np.exp(-np.sqrt(r2) / 14)
    if rng.random() < .15:
        t = rng.uniform(0, np.pi / 2)
        s, c = np.abs(x * np.cos(t) + y * np.sin(t)), np.abs(y * np.cos(t) - x * np.sin(t))
        halo = halo + rng.uniform(.005, .05) * (np.exp(-(s / .8) ** 2 - c / 9) + np.exp(-(c / .8) ** 2 - s / 9))
    k = k + halo * (rng.random() < .8)
    return (k / k.max() * np.clip((half - np.sqrt(x * x + y * y)) / 6, 0, 1)).astype(np.float32)


def expose(rng, sky, pixels):
    """Adds stars and noise to a crop of make_sky(). Returns (seen, noisy without stars, clean), and the noise level."""
    h, w = sky.shape[:2]
    level = np.exp(rng.uniform(np.log(.0015), np.log(.04)))  # linear brightness of the sky background
    # Light-pollution removal leaves only part of the background light, but all of its noise
    left = rng.uniform(.15, 1)
    clean = np.minimum(sky * level, 1)
    sigma = level * np.exp(rng.uniform(np.log(.006), np.log(.35)))
    pad = 40
    dots = np.zeros((h + 2 * pad, w + 2 * pad, 3), np.float32)
    count = rng.poisson(pixels * np.exp(rng.uniform(np.log(.0003), np.log(.02)))) if rng.random() < .95 else 0
    if count:
        peak = sigma * rng.uniform(1, 4) * (rng.pareto(rng.uniform(.75, 1.4), count) + .3)
        peak = np.minimum(peak, np.exp(rng.uniform(np.log(1), np.log(60))))
        px, py = rng.uniform(1, w + 2 * pad - 2, count), rng.uniform(1, h + 2 * pad - 2, count)
        t = rng.normal(0, 1, count) * rng.uniform(.1, .45)
        tint = np.stack([1 + .5 * t, np.ones(count), 1 - .6 * t], 1).clip(.15, 2.5)
        ix, iy = px.astype(int), py.astype(int)
        fx, fy = px - ix, py - iy
        for dx, dy, k in ((0, 0, (1 - fx) * (1 - fy)), (1, 0, fx * (1 - fy)), (0, 1, (1 - fx) * fy), (1, 1, fx * fy)):
            np.add.at(dots, (iy + dy, ix + dx), (peak * k)[:, None] * tint)
        dots = cv2.filter2D(dots, -1, _psf(rng), borderType=cv2.BORDER_CONSTANT)
    stars = np.maximum(dots[pad:pad + h, pad:pad + w], 0)
    # Photon noise follows the light; aligning frames smears noise over neighbouring pixels
    grain = rng.standard_normal((h, w, 3)).astype(np.float32)
    if rng.random() < .7:
        s = rng.uniform(.25, .9)
        grain = cv2.GaussianBlur(grain, (0, 0), s)
        grain /= grain.std()
    grain *= rng.uniform(.7, 1.6, 3).astype(np.float32)
    full = np.minimum(clean + stars, 1)
    dark = clean - level * (1 - left)
    noise = grain * sigma * np.sqrt(np.maximum(.15 + .85 * full / level, .05))
    seen = np.minimum(full, 1) - level * (1 - left) + noise
    bare = dark + grain * sigma * np.sqrt(np.maximum(.15 + .85 * clean / level, .05))
    return seen, bare, dark, level * left, sigma


def curve(x, middle, sigma):
    """The space the network works in: noise has the same size in every picture, and bright stars stay in range."""
    return np.arcsinh((x - middle) / (6 * sigma)) / 6


def sample(rng, pool, size):
    sky = pool[rng.integers(len(pool))]
    y, x = rng.integers(0, sky.shape[0] - size, 2)
    crop = np.rot90(sky[y:y + size, x:x + size], rng.integers(4))
    if rng.random() < .5:
        crop = crop[:, ::-1]
    crop = np.ascontiguousarray(crop[..., rng.permutation(3)]) * rng.uniform(.97, 1.03, 3).astype(np.float32)
    seen, bare, clean, middle, sigma = expose(rng, crop, size * size)
    sigma *= rng.uniform(.8, 1.25)  # the app measures the noise, not perfectly
    middle *= rng.uniform(.7, 1.3)
    a, b, c = (curve(v, middle, sigma).astype(np.float32) for v in (seen, bare, clean))
    return a, np.concatenate([a - b, b - c], -1)  # what to take off: stars, then noise
