#ifndef IMAGE_UTILS_H
#define IMAGE_UTILS_H

// Perceptual image hashing, to recognise the live map image (map_index.h).

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <iomanip>
#include <sstream>
#include <string>
#include <vector>

namespace ImageUtils {
    inline uint8_t Luma(const uint8_t *pixel, int channels) {
        if (channels >= 3) {
            return static_cast<uint8_t>((pixel[0] * 299 + pixel[1] * 587 + pixel[2] * 114) / 1000);
        }
        return pixel[0];
    }

    // Average RGB of the pixels that aren't mostly transparent
    inline void MeanColor(const uint8_t *pixels, int width, int height, int channels, float out[3]) {
        double sum[3] = {0, 0, 0};
        size_t count = 0;
        for (size_t i = 0, n = static_cast<size_t>(width) * height; i < n; ++i) {
            const uint8_t *px = pixels + i * channels;
            if (channels == 4 && px[3] < 128) {
                continue;
            }
            for (int c = 0; c < 3; ++c) {
                sum[c] += px[channels >= 3 ? c : 0];
            }
            ++count;
        }
        for (int c = 0; c < 3; ++c) {
            out[c] = count ? static_cast<float>(sum[c] / count) : 0.0f;
        }
    }

    // 64-bit perceptual hash (pHash) as 16 hex digits; empty for invalid input.
    // Compare hashes by Hamming distance.
    inline std::string PerceptualHash(const uint8_t *pixels, int width, int height, int channels) {
        if (!pixels || width <= 0 || height <= 0 || channels <= 0) {
            return {};
        }
        constexpr double PI = 3.14159265358979323846;
        constexpr int SAMPLE_SIZE = 32;
        constexpr int HASH_SIZE = 8;

        // Box-sample to 32x32 grey
        std::vector<double> grey(SAMPLE_SIZE * SAMPLE_SIZE, 0.0);
        for (int y = 0; y < SAMPLE_SIZE; ++y) {
            for (int x = 0; x < SAMPLE_SIZE; ++x) {
                const int x0 = x * width / SAMPLE_SIZE, x1 = (x + 1) * width / SAMPLE_SIZE;
                const int y0 = y * height / SAMPLE_SIZE, y1 = (y + 1) * height / SAMPLE_SIZE;
                double sum = 0.0;
                int count = 0;
                for (int py = y0; py < y1; ++py) {
                    for (int px = x0; px < x1; ++px) {
                        sum += Luma(&pixels[(py * width + px) * channels], channels);
                        ++count;
                    }
                }
                if (count > 0) {
                    grey[y * SAMPLE_SIZE + x] = sum / count;
                }
            }
        }

        // DCT-II basis for the 8x8 lowest frequencies
        std::vector<std::vector<double>> basis(HASH_SIZE, std::vector<double>(SAMPLE_SIZE));
        for (int u = 0; u < HASH_SIZE; ++u) {
            for (int i = 0; i < SAMPLE_SIZE; ++i) {
                basis[u][i] = std::cos(PI * u * (2.0 * i + 1.0) / (2.0 * SAMPLE_SIZE));
            }
        }

        std::vector<double> dct(HASH_SIZE * HASH_SIZE, 0.0);
        for (int u = 0; u < HASH_SIZE; ++u) {
            for (int v = 0; v < HASH_SIZE; ++v) {
                double sum = 0.0;
                for (int i = 0; i < SAMPLE_SIZE; ++i) {
                    for (int j = 0; j < SAMPLE_SIZE; ++j) {
                        sum += grey[i * SAMPLE_SIZE + j] * basis[u][i] * basis[v][j];
                    }
                }
                const double cu = u == 0 ? std::sqrt(1.0 / SAMPLE_SIZE) : std::sqrt(2.0 / SAMPLE_SIZE);
                const double cv = v == 0 ? std::sqrt(1.0 / SAMPLE_SIZE) : std::sqrt(2.0 / SAMPLE_SIZE);
                dct[u * HASH_SIZE + v] = cu * cv * sum;
            }
        }

        // Median without the DC term, so brightness doesn't matter
        std::vector<double> sorted(dct.begin() + 1, dct.end());
        std::sort(sorted.begin(), sorted.end());
        const double median = sorted[sorted.size() / 2];

        uint64_t hash = 0;
        for (int i = 0; i < HASH_SIZE * HASH_SIZE; ++i) {
            if (dct[i] > median) {
                hash |= 1ULL << (63 - i);
            }
        }

        std::ostringstream out;
        out << std::hex << std::setw(16) << std::setfill('0') << hash;
        return out.str();
    }
}

#endif // IMAGE_UTILS_H
