#include <cstdint>
#include <cmath>
#include <cstdio>
#include <string>

// ---------- 24 位无重复序列 ----------
static constexpr uint32_t M    = 1u << 24;
static constexpr uint32_t MASK = M - 1u;

static inline uint32_t bitrev24(uint32_t x) {
    x = ((x & 0x555555u) << 1) | ((x >> 1) & 0x555555u);
    x = ((x & 0x333333u) << 2) | ((x >> 2) & 0x333333u);
    x = ((x & 0x0F0F0Fu) << 4) | ((x >> 4) & 0x0F0F0Fu);
    x = ((x & 0x0000FFu) << 16) | (x & 0x00FF00u) | ((x >> 16) & 0x0000FFu);
    return x & 0xFFFFFFu;
}

static inline uint32_t f(uint32_t n) {
    uint32_t t = (n - 1u) & MASK;
    uint32_t x = (0x9E3779u * t + 0xEBCA6Bu) & MASK;
    return bitrev24(x);
}

// ---------- 移植 colorsys.hls_to_rgb(h, l, s) ----------
static inline double v_channel(double m1, double m2, double hue) {
    hue -= std::floor(hue);                 // 对负数同样映射到 [0,1)
    if (hue < 1.0 / 6.0) return m1 + (m2 - m1) * hue * 6.0;
    if (hue < 0.5)       return m2;
    if (hue < 2.0 / 3.0) return m1 + (m2 - m1) * (2.0 / 3.0 - hue) * 6.0;
    return m1;
}

static inline void hls_to_rgb(double h, double l, double s,
                              double& r, double& g, double& b) {
    if (s == 0.0) { r = g = b = l; return; }
    double m2 = (l <= 0.5) ? l * (1.0 + s) : l + s - l * s;
    double m1 = 2.0 * l - m2;
    r = v_channel(m1, m2, h + 1.0 / 3.0);
    g = v_channel(m1, m2, h);
    b = v_channel(m1, m2, h - 1.0 / 3.0);
}

static inline uint8_t to8(double x) {
    long v = std::lround(x * 255.0);
    if (v < 0)   v = 0;
    if (v > 255) v = 255;
    return static_cast<uint8_t>(v);
}

// ---------- 对外接口：n 从 1 开始，返回 "#RRGGBB" ----------
std::string color_hex(uint32_t n) {
    static const double PHI = 0.6180339887498949;   // 黄金比

    double   H = std::fmod(n * PHI, 1.0);           // 相邻色相差约 137°/222°
    uint32_t v = f(n);
    uint32_t s = (v >> 7) & 0x7Fu;                  // 7 位饱和
    uint32_t l =  v       & 0x7Fu;                  // 7 位亮度

    double S = 0.40 + (s / 127.0) * 0.25;           // [0.40, 0.65]
    double L = 0.45 + (l / 127.0) * 0.25;           // [0.45, 0.70]

    double r, g, b;
    hls_to_rgb(H, L, S, r, g, b);

    char buf[8];
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X",
                  to8(r), to8(g), to8(b));
    return std::string(buf);
}

// ---------- 示例 ----------
int main() {
    for (uint32_t n = 1; n <= 20; ++n) {
        std::printf("%2u  %s\n", n, color_hex(n).c_str());
    }
    return 0;
}