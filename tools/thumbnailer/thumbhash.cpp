#include "thumbhash.hpp"

#include <algorithm>
#include <cmath>

namespace thumbhash {

namespace {

int roundJs(double v) { return int(std::floor(v + 0.5)); }

struct Channel {
    double dc = 0, scale = 0;
    std::vector<double> ac;
};

Channel encodeChannel(const std::vector<double> &channel, int w, int h, int nx, int ny) {
    Channel out;
    std::vector<double> fx(static_cast<size_t>(w));
    for (int cy = 0; cy < ny; ++cy) {
        for (int cx = 0; cx * ny < nx * (ny - cy); ++cx) {
            double f = 0;
            for (int x = 0; x < w; ++x) fx[size_t(x)] = std::cos(M_PI / w * cx * (x + 0.5));
            for (int y = 0; y < h; ++y) {
                const double fy = std::cos(M_PI / h * cy * (y + 0.5));
                for (int x = 0; x < w; ++x) f += channel[size_t(x + y * w)] * fx[size_t(x)] * fy;
            }
            f /= w * h;
            if (cx || cy) {
                out.ac.push_back(f);
                out.scale = std::max(out.scale, std::abs(f));
            } else {
                out.dc = f;
            }
        }
    }
    if (out.scale > 0)
        for (double &v : out.ac) v = 0.5 + 0.5 / out.scale * v;
    return out;
}

}  // namespace

std::string encode(const Rgba &img) {
    if (img.empty() || img.w > 100 || img.h > 100) return {};
    const int w = img.w, h = img.h;
    const uint8_t *data = img.px.data();

    double avgR = 0, avgG = 0, avgB = 0, avgA = 0;
    for (int i = 0; i < w * h; ++i) {
        const uint8_t *px = data + size_t(i) * 4;
        const double alpha = px[3] / 255.0;
        avgR += alpha / 255.0 * px[0];
        avgG += alpha / 255.0 * px[1];
        avgB += alpha / 255.0 * px[2];
        avgA += alpha;
    }
    if (avgA > 0) {
        avgR /= avgA;
        avgG /= avgA;
        avgB /= avgA;
    }

    const bool hasAlpha = avgA < w * h;
    const int lLimit = hasAlpha ? 5 : 7;
    const int lx = std::max(1, roundJs(double(lLimit * w) / std::max(w, h)));
    const int ly = std::max(1, roundJs(double(lLimit * h) / std::max(w, h)));
    const size_t n = size_t(w) * size_t(h);
    std::vector<double> l(n), p(n), q(n), a(n);
    for (size_t i = 0; i < n; ++i) {
        const uint8_t *px = data + i * 4;
        const double alpha = px[3] / 255.0;
        const double r = avgR * (1 - alpha) + alpha / 255.0 * px[0];
        const double g = avgG * (1 - alpha) + alpha / 255.0 * px[1];
        const double b = avgB * (1 - alpha) + alpha / 255.0 * px[2];
        l[i] = (r + g + b) / 3;
        p[i] = (r + g) / 2 - b;
        q[i] = r - g;
        a[i] = alpha;
    }

    const Channel L = encodeChannel(l, w, h, std::max(3, lx), std::max(3, ly));
    const Channel P = encodeChannel(p, w, h, 3, 3);
    const Channel Q = encodeChannel(q, w, h, 3, 3);
    const Channel A = hasAlpha ? encodeChannel(a, w, h, 5, 5) : Channel();

    const bool landscape = w > h;
    const uint32_t header24 = uint32_t(roundJs(63 * L.dc)) | (uint32_t(roundJs(31.5 + 31.5 * P.dc)) << 6) |
                              (uint32_t(roundJs(31.5 + 31.5 * Q.dc)) << 12) | (uint32_t(roundJs(31 * L.scale)) << 18) |
                              (uint32_t(hasAlpha) << 23);
    const uint32_t header16 = uint32_t(landscape ? ly : lx) | (uint32_t(roundJs(63 * P.scale)) << 3) |
                              (uint32_t(roundJs(63 * Q.scale)) << 9) | (uint32_t(landscape) << 15);
    const int acStart = hasAlpha ? 6 : 5;
    const int acCount = int(L.ac.size() + P.ac.size() + Q.ac.size() + (hasAlpha ? A.ac.size() : 0));
    std::string hash(size_t(acStart + (acCount + 1) / 2), '\0');
    hash[0] = char(header24 & 255);
    hash[1] = char((header24 >> 8) & 255);
    hash[2] = char(header24 >> 16);
    hash[3] = char(header16 & 255);
    hash[4] = char(header16 >> 8);
    if (hasAlpha) hash[5] = char(roundJs(15 * A.dc) | (roundJs(15 * A.scale) << 4));
    int index = 0;
    auto put = [&](const std::vector<double> &ac) {
        for (double f : ac) {
            char &c = hash[size_t(acStart + (index >> 1))];
            c = char(uint8_t(c) | (roundJs(15 * f) << ((index & 1) << 2)));
            ++index;
        }
    };
    put(L.ac);
    put(P.ac);
    put(Q.ac);
    if (hasAlpha) put(A.ac);
    return hash;
}

Rgba decode(const std::string &bytes) {
    if (bytes.size() < 5) return {};
    auto at = [&](size_t i) { return i < bytes.size() ? int(uint8_t(bytes[i])) : 0; };
    const int header24 = at(0) | (at(1) << 8) | (at(2) << 16);
    const int header16 = at(3) | (at(4) << 8);
    const double lDc = (header24 & 63) / 63.0;
    const double pDc = ((header24 >> 6) & 63) / 31.5 - 1;
    const double qDc = ((header24 >> 12) & 63) / 31.5 - 1;
    const double lScale = ((header24 >> 18) & 31) / 31.0;
    const bool hasAlpha = header24 >> 23;
    const double pScale = ((header16 >> 3) & 63) / 63.0;
    const double qScale = ((header16 >> 9) & 63) / 63.0;
    const bool landscape = header16 >> 15;
    const int lx = std::max(3, landscape ? (hasAlpha ? 5 : 7) : header16 & 7);
    const int ly = std::max(3, landscape ? header16 & 7 : (hasAlpha ? 5 : 7));
    const double aDc = hasAlpha ? (at(5) & 15) / 15.0 : 1;
    const double aScale = (at(5) >> 4) / 15.0;

    const size_t acStart = hasAlpha ? 6 : 5;
    int index = 0;
    auto channel = [&](int nx, int ny, double scale) {
        std::vector<double> ac;
        for (int cy = 0; cy < ny; ++cy)
            for (int cx = cy ? 0 : 1; cx * ny < nx * (ny - cy); ++cx, ++index)
                ac.push_back((((at(acStart + size_t(index >> 1)) >> ((index & 1) << 2)) & 15) / 7.5 - 1) * scale);
        return ac;
    };
    const std::vector<double> lAc = channel(lx, ly, lScale);
    const std::vector<double> pAc = channel(3, 3, pScale * 1.25);
    const std::vector<double> qAc = channel(3, 3, qScale * 1.25);
    const std::vector<double> aAc = hasAlpha ? channel(5, 5, aScale) : std::vector<double>();

    // The aspect ratio, as thumbHashToApproximateAspectRatio has it.
    const int rx = landscape ? (hasAlpha ? 5 : 7) : at(3) & 7;
    const int ry = landscape ? at(3) & 7 : (hasAlpha ? 5 : 7);
    if (rx < 1 || ry < 1) return {};
    const double ratio = double(rx) / ry;
    const int w = std::max(1, roundJs(ratio > 1 ? 32 : 32 * ratio));
    const int h = std::max(1, roundJs(ratio > 1 ? 32 / ratio : 32));

    Rgba out;
    out.w = w;
    out.h = h;
    out.px.resize(size_t(w) * size_t(h) * 4);
    std::vector<double> fx(size_t(std::max(lx, hasAlpha ? 5 : 3))), fy(size_t(std::max(ly, hasAlpha ? 5 : 3)));
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            double l = lDc, p = pDc, q = qDc, a = aDc;
            for (size_t cx = 0; cx < fx.size(); ++cx) fx[cx] = std::cos(M_PI / w * (x + 0.5) * double(cx));
            for (size_t cy = 0; cy < fy.size(); ++cy) fy[cy] = std::cos(M_PI / h * (y + 0.5) * double(cy));
            for (int cy = 0, j = 0; cy < ly; ++cy) {
                const double fy2 = fy[size_t(cy)] * 2;
                for (int cx = cy ? 0 : 1; cx * ly < lx * (ly - cy); ++cx, ++j) l += lAc[size_t(j)] * fx[size_t(cx)] * fy2;
            }
            for (int cy = 0, j = 0; cy < 3; ++cy) {
                const double fy2 = fy[size_t(cy)] * 2;
                for (int cx = cy ? 0 : 1; cx < 3 - cy; ++cx, ++j) {
                    const double f = fx[size_t(cx)] * fy2;
                    p += pAc[size_t(j)] * f;
                    q += qAc[size_t(j)] * f;
                }
            }
            if (hasAlpha) {
                for (int cy = 0, j = 0; cy < 5; ++cy) {
                    const double fy2 = fy[size_t(cy)] * 2;
                    for (int cx = cy ? 0 : 1; cx < 5 - cy; ++cx, ++j) a += aAc[size_t(j)] * fx[size_t(cx)] * fy2;
                }
            }
            const double b = l - 2.0 / 3 * p;
            const double r = (3 * l - b + q) / 2;
            const double g = r - q;
            uint8_t *px = out.px.data() + (size_t(y) * size_t(w) + size_t(x)) * 4;
            px[0] = uint8_t(std::max(0.0, 255 * std::min(1.0, r)));
            px[1] = uint8_t(std::max(0.0, 255 * std::min(1.0, g)));
            px[2] = uint8_t(std::max(0.0, 255 * std::min(1.0, b)));
            px[3] = uint8_t(std::max(0.0, 255 * std::min(1.0, a)));
        }
    }
    return out;
}

}  // namespace thumbhash
