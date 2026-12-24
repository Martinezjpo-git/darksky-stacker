"""Trains the app's star and noise network. See README.md in this folder.

    python train.py --minutes 60 --out ../app/src/main/assets/sky_net.bin

Written for Keras 3, so it runs on PyTorch, TensorFlow or JAX, on a graphics card if there is one:
    KERAS_BACKEND=torch python train.py ...
"""
import argparse
import multiprocessing as mp
import struct
import time

import numpy as np

import skies

WIDTHS = (32, 48, 64, 96)


def build(keras):
    """A small U-Net. Half resolution first, which quarters the work; the app's C++ mirrors it layer by layer."""
    L = keras.layers
    conv = lambda n, k=3, s=1: L.Conv2D(n, k, strides=s, padding="same" if s == 1 else "valid", activation="relu", kernel_initializer="he_normal")
    pic = keras.Input((None, None, 3))
    x = L.Conv2D(WIDTHS[0], 2, strides=2, activation="relu", kernel_initializer="he_normal")(pic)
    more = lambda x, n: L.Add()([x, conv(n)(x)])  # a layer that adds to what is there, which trains far better
    x = more(x, WIDTHS[0])
    x = more(x, WIDTHS[0])
    skips = [x]
    for w in WIDTHS[1:]:
        x = conv(w, 2, 2)(x)
        x = more(x, w)
        x = more(x, w)
        skips.append(x)
    x = more(x, WIDTHS[-1])
    for w, skip in zip(WIDTHS[-2::-1], skips[-2::-1]):
        x = L.Conv2D(w, 1)(x)
        x = L.UpSampling2D(2, interpolation="nearest")(x)
        x = L.Add()([x, skip])
        x = more(x, w)
        x = more(x, w)
    # Six values for each of the 2 x 2 pixels
    x = L.Conv2D(24, 3, padding="same", kernel_initializer="zeros")(x)
    return keras.Model(pic, x)


def fold(target):
    """(h, w, 6) -> (h/2, w/2, 24), the order the last layer uses"""
    return np.concatenate([target[:, dy::2, dx::2] for dy in (0, 1) for dx in (0, 1)], -1)


def _feed(seed, skies_n, size, batch, queue):
    rng = np.random.default_rng(seed)
    pool = [skies.make_sky(rng) for _ in range(skies_n)]
    made = 0
    while True:
        got = [skies.sample(rng, pool, size) for _ in range(batch)]
        queue.put((np.stack([g[0] for g in got]), fold(np.stack([g[1] for g in got]))))
        made += 1
        if made % 12 == 0:
            pool[rng.integers(len(pool))] = skies.make_sky(rng)


def _held_out(size, count=192):
    rng = np.random.default_rng(424242)
    pool = [skies.make_sky(rng) for _ in range(24)]
    got = [skies.sample(rng, pool, size) for _ in range(count)]
    return np.stack([g[0] for g in got]), fold(np.stack([g[1] for g in got]))


def _score(model, x, y):
    """How much of the stars and of the noise is left on skies the network never saw. 100% = did nothing."""
    d = np.concatenate([np.asarray(model(x[i:i + 16], training=False)) for i in range(0, len(x), 16)]) - y
    s = np.arange(24) % 6 < 3
    left = lambda pick: np.sqrt((d[..., pick] ** 2).mean() / (y[..., pick] ** 2).mean())
    return f"stars left {left(s):.1%}  noise left {left(~s):.1%}"


def export(model, path):
    """'DSN1', layer count, then for each layer: kernel, inputs, outputs, weights and biases as 16-bit floats."""
    layers = [l for l in model.layers if l.__class__.__name__ == "Conv2D"]
    with open(path, "wb") as f:
        f.write(b"DSN1" + struct.pack("<I", len(layers)))
        for l in layers:
            w, b = [np.asarray(v, np.float32) for v in l.get_weights()]
            f.write(struct.pack("<3I", w.shape[0], w.shape[2], w.shape[3]))
            f.write(np.transpose(w, (3, 2, 0, 1)).astype("<f2").tobytes())  # out, in, y, x
            f.write(b.astype("<f2").tobytes())


def main():
    a = argparse.ArgumentParser()
    a.add_argument("--minutes", type=float, default=60)
    a.add_argument("--size", type=int, default=128)
    a.add_argument("--batch", type=int, default=16)
    a.add_argument("--rate", type=float, default=1.5e-3)
    a.add_argument("--workers", type=int, default=1)
    a.add_argument("--settle", action="store_true", help="second phase: see loss()")
    a.add_argument("--resume")
    a.add_argument("--out", default="sky_net.bin")
    o = a.parse_args()

    ctx = mp.get_context("spawn")
    queue = ctx.Queue(24)
    feeders = [ctx.Process(target=_feed, args=(int(time.time()) % 100000 + i, 24, o.size, o.batch, queue), daemon=True) for i in range(o.workers)]
    for p in feeders:
        p.start()

    import keras
    model = build(keras)
    if o.resume:
        model.load_weights(o.resume)
    print("weights:", model.count_params(), flush=True)

    ops = keras.ops
    rate = keras.Variable(o.rate, trainable=False)

    def loss(want, got):
        err = lambda d, w=1.0: ops.mean(w * ops.sqrt(d * d + 1e-6))
        # Each part, and the clean picture they add up to
        stars = lambda t: ops.concatenate([t[..., i:i + 3] for i in range(0, 24, 6)], -1)
        noise = lambda t: ops.concatenate([t[..., i + 3:i + 6] for i in range(0, 24, 6)], -1)
        ds, dn = stars(want) - stars(got), noise(want) - noise(got)
        # Most pixels hold no star, so without extra weight on those that do, "no stars anywhere" is a trap
        # training never leaves. Squares make the bright ones count.
        # But that weight also teaches it to take off a little too much, which leaves dark smudges. --settle lowers
        # it and compares the smoothed sky as well, where a smudge shows and noise does not.
        weight = 1 + (.5 if o.settle else 3) * ops.minimum(stars(want) * 20, 1.0)
        total = err(ds, weight) + 6 * ops.mean(ds * ds) + .5 * err(dn) + .5 * err(ds + dn, weight)
        if o.settle:
            d = sum((ds + dn)[..., i:i + 3] for i in range(0, 12, 3)) / 4
            for size in (3, 7):
                total = total + 1.5 * err(ops.average_pool(d, size, 1, "valid"))
        return total

    model.compile(optimizer=keras.optimizers.Adam(o.rate, clipnorm=1.0, use_ema=True, ema_momentum=.998), loss=loss)
    test = _held_out(o.size)
    start, step, shown = time.time(), 0, time.time()
    while True:
        done = (time.time() - start) / 60 / o.minutes
        if done >= 1:
            break
        x, y = queue.get()
        model.optimizer.learning_rate = o.rate * min(1, step / 500 + .02) * (.5 + .5 * np.cos(np.pi * done)) + 1e-5
        model.train_on_batch(x, y)
        step += 1
        if time.time() - shown > 120:
            shown = time.time()
            print(f"{(shown - start) / 60:6.1f} min  step {step:6d}  {_score(model, *test)}", flush=True)
            model.save_weights(o.out + ".weights.h5")
    model.optimizer.finalize_variable_values(model.trainable_variables)  # use the running average
    model.save_weights(o.out + ".weights.h5")
    print("final", _score(model, *test))
    export(model, o.out)
    for p in feeders:
        p.terminate()
    print("saved", o.out)


if __name__ == "__main__":
    main()
