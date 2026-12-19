/* Forced into mbe_tone_detect.c and mbe_tone_fit.c only (see CMakeLists.txt): the ESP32 and ESP32-S3 have a
 * single-precision FPU and emulate double in software, and the encoder's per-frame tone detector computes in
 * double. In single precision it is 13 times faster (ESP32: 47 ms -> 3.6 ms per 20 ms frame) and encodes the
 * same bits on speech. The vendor source stays unmodified. */
#pragma once
#include <math.h>
#include <stdlib.h>
#include <string.h>
#define double float
#define sqrt sqrtf
#define cos cosf
#define sin sinf
#define exp expf
#define log logf
#define log10 log10f
#define pow powf
#define fabs fabsf
#define floor floorf
#define ceil ceilf
#define atan2 atan2f
#define atan atanf
#define fmax fmaxf
#define fmin fminf
#define round roundf
#define lround lroundf
#define tan tanf
#define acos acosf
#define asin asinf
#define fmod fmodf
#define exp2 exp2f
#define log2 log2f
#define hypot hypotf
