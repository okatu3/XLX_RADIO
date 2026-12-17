#include "dsp.h"

#include <math.h>

void dsp_lowpass(float *h, int n, float fc, float gain)
{
    const float pi = 3.14159265f;
    float sum = 0.0f;
    for (int i = 0; i < n; ++i) {
        float m = (float)i - (float)(n - 1) / 2.0f;
        float s = m == 0.0f ? 2.0f * fc : sinf(2.0f * pi * fc * m) / (pi * m);
        float w = 0.42f - 0.5f * cosf(2.0f * pi * (float)i / (float)(n - 1)) +
                  0.08f * cosf(4.0f * pi * (float)i / (float)(n - 1));
        h[i] = s * w;
        sum += h[i];
    }
    for (int i = 0; i < n; ++i) {
        h[i] *= gain / sum;
    }
}
