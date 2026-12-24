# The star and noise network

`train.py` trains the small neural network behind "Find stars with AI" and "Use AI for the sky". The app only needs the result, `app/src/main/assets/sky_net.bin` (1.1 MB). Building the app does not run anything in this folder.

The training pictures are simulated by `skies.py`: random nebulae, filaments, dust, galaxies and horizons, with stars and camera noise added. The network sees a picture with stars and noise and learns what to take off. No photographs are used, so the weights carry nobody else's licence. It also means the network has never seen a real sky.

## Training a better one

The weights in the app were trained for about two hours on two processor cores: 90 minutes, then 35 with `--settle`. A graphics card can do far more in the same time.

    python -m venv .venv
    .venv/bin/pip install -r requirements.txt        # Windows: .venv\Scripts\pip
    python train.py --minutes 600 --batch 64 --size 192 --workers 6 --out first.bin
    python train.py --minutes 120 --batch 64 --size 192 --workers 6 --settle --rate 0.0004 --resume first.bin.weights.h5 --out ../app/src/main/assets/sky_net.bin

- `KERAS_BACKEND=torch` (or `tensorflow`, `jax`) chooses the library Keras runs on. On Windows, PyTorch is the one that uses an NVIDIA card. Training has only been run with TensorFlow on a processor so far.
- The second run, with `--settle`, matters. Without it the network takes off slightly too much and leaves dark smudges where stars were.
- `--resume` carries on from an earlier run.
- Every two minutes it prints how much of the stars and noise is left on skies it never trains on. Lower is better.

The layer sizes are fixed in both `train.py` (`build`) and `sky_net.cpp` (`kShapes`, `SkyNet::window`). The app refuses a file that does not match. After replacing the weights, run the [engine tests](../README.md#engine-tests), then compare a few of your own pictures with the switch on and off.
