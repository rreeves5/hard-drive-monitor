#include "tray_icon.hpp"
#include "tray_icons.h"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace hdmon::tray {
namespace {

// Area-average scale with alpha-weighted RGB (straight alpha in, straight out).
void scale_rgba(const std::uint8_t* src, int sw, int sh,
                std::uint8_t* dst, int dw, int dh) {
    for (int y = 0; y < dh; ++y) {
        const double y0 = static_cast<double>(y) * sh / dh;
        const double y1 = static_cast<double>(y + 1) * sh / dh;
        const int iy0 = static_cast<int>(y0);
        const int iy1 = std::min(sh, static_cast<int>(std::ceil(y1)));
        for (int x = 0; x < dw; ++x) {
            const double x0 = static_cast<double>(x) * sw / dw;
            const double x1 = static_cast<double>(x + 1) * sw / dw;
            const int ix0 = static_cast<int>(x0);
            const int ix1 = std::min(sw, static_cast<int>(std::ceil(x1)));
            double ar = 0, ag = 0, ab = 0, aa = 0, area = 0;
            for (int iy = iy0; iy < iy1; ++iy) {
                const double yw = std::min(y1, static_cast<double>(iy + 1)) - std::max(y0, static_cast<double>(iy));
                if (yw <= 0) continue;
                for (int ix = ix0; ix < ix1; ++ix) {
                    const double xw = std::min(x1, static_cast<double>(ix + 1)) - std::max(x0, static_cast<double>(ix));
                    if (xw <= 0) continue;
                    const double w = xw * yw;
                    const std::uint8_t* p = src + (iy * sw + ix) * 4;
                    const double aw = p[3] * w;
                    ar += p[0] * aw;
                    ag += p[1] * aw;
                    ab += p[2] * aw;
                    aa += aw;
                    area += w;
                }
            }
            std::uint8_t* d = dst + (y * dw + x) * 4;
            if (aa > 0 && area > 0) {
                d[0] = static_cast<std::uint8_t>(ar / aa + 0.5);
                d[1] = static_cast<std::uint8_t>(ag / aa + 0.5);
                d[2] = static_cast<std::uint8_t>(ab / aa + 0.5);
                d[3] = static_cast<std::uint8_t>(std::min(255.0, aa / area + 0.5));
            } else {
                d[0] = d[1] = d[2] = d[3] = 0;
            }
        }
    }
}

int size_index(int size) {
    for (int i = 0; i < TRAY_SIZE_COUNT; ++i)
        if (TRAY_SIZES[i] == size) return i;
    return -1;
}

bool same(palette::Rgb a, const char* hex) {
    const palette::Rgb b = palette::to_rgb(hex);
    return a.r == b.r && a.g == b.g && a.b == b.b;
}

}  // namespace

Status status_from_rgb(palette::Rgb c) {
    if (same(c, palette::STATUS_OK)) return Status::Ok;
    if (same(c, palette::STATUS_WARNING)) return Status::Warning;
    if (same(c, palette::STATUS_CRITICAL)) return Status::Critical;
    return Status::Unknown;
}

int nearest_size(int size) {
    int best = TRAY_SIZES[0];
    for (int i = 0; i < TRAY_SIZE_COUNT; ++i) {
        const int d = std::abs(TRAY_SIZES[i] - size), bd = std::abs(best - size);
        if (d < bd || (d == bd && TRAY_SIZES[i] > best)) best = TRAY_SIZES[i];
    }
    return best;
}

const std::uint8_t* bitmap(Status status, int size) {
    const int i = size_index(size);
    return i < 0 ? nullptr : TRAY_BITMAPS[static_cast<int>(status)][i];
}

void render(std::uint8_t* rgba, int size, palette::Rgb status) {
    if (size <= 0) return;
    const int src = nearest_size(size);
    const std::uint8_t* bmp = bitmap(status_from_rgb(status), src);
    if (src == size) {
        std::memcpy(rgba, bmp, static_cast<size_t>(size) * static_cast<size_t>(size) * 4);
        return;
    }
    scale_rgba(bmp, src, src, rgba, size, size);
}

}  // namespace hdmon::tray
