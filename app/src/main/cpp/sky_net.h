#pragma once

#include "image_types.h"
#include <cstdint>
#include <memory>
#include <vector>

namespace darksky {

// Runs the app's small neural network, which tells stars and noise from sky (trained by ml/train.py).
// Plain convolutions on the processor: no extra libraries, no network connection, the same result everywhere.
class SkyNet {
public:
    // Reads the weights file made by ml/train.py. Null when it is damaged or has another shape.
    static std::shared_ptr<const SkyNet> parse(const uint8_t* data, size_t size);

    // in: three planes in the network's own brightness scale (see AstroEditor::separate).
    // stars and noise receive what to take off each. Planes are w x h.
    void run(const float* const in[3], int w, int h, float* const stars[3], float* const noise[3]) const;

private:
    struct Conv {
        int k = 0, in = 0, out = 0;
        std::vector<float> w; // blocks of 8 outputs: for each input value of the patch, 8 weights
        std::vector<float> bias;
    };
    // Channels last, with a border of one pixel of zeros so a 3 x 3 patch never needs a bounds check.
    struct Map {
        int w = 0, h = 0, c = 0;
        std::vector<float> v;
        void shape(int width, int height, int channels);
        float* at(int x, int y) { return v.data() + (static_cast<size_t>(y + 1) * (w + 2) + x + 1) * c; }
        const float* at(int x, int y) const { return v.data() + (static_cast<size_t>(y + 1) * (w + 2) + x + 1) * c; }
    };
    static void apply(const Conv& f, const Map& in, Map& out, int stride, bool relu);
    void window(const Map& picture, Map& result) const;

    std::vector<Conv> mConvs;
};

} // namespace darksky
