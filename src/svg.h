//! SVG 路径子集解析：支持 M/L/H/V/C/S/Q/T/Z 的绝对与相对写法。
//!
//! 与 C#/Rust 两个版本保持同一子集；只服务于仓库里的光标图形，
//! 遇到弧线 A 直接报错，避免静默画错。

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <string>
#include <vector>

struct SvgCommand {
    enum class Kind { Move, Line, Cubic, Quad, Close };
    Kind kind = Kind::Move;
    float x1 = 0.0f;
    float y1 = 0.0f;
    float x2 = 0.0f;
    float y2 = 0.0f;
    float x = 0.0f;
    float y = 0.0f;
};

struct SvgPath {
    std::vector<SvgCommand> commands;
    float minX = 0.0f;
    float minY = 0.0f;
    float maxX = 0.0f;
    float maxY = 0.0f;
};

namespace svg_detail {

class Lexer {
public:
    explicit Lexer(const std::string& text) : text_(text) {}

    bool atEnd() const { return index_ >= text_.size(); }

    void skipSeparators() {
        while (index_ < text_.size()) {
            const char c = text_[index_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == ',') {
                ++index_;
            } else {
                break;
            }
        }
    }

    char peek() const { return index_ < text_.size() ? text_[index_] : '\0'; }

    char take() { return text_[index_++]; }

    bool readNumber(double& value) {
        skipSeparators();
        const std::size_t start = index_;
        if (index_ < text_.size() && (text_[index_] == '+' || text_[index_] == '-')) {
            ++index_;
        }
        int digits = 0;
        while (index_ < text_.size() &&
               ((text_[index_] >= '0' && text_[index_] <= '9') || text_[index_] == '.')) {
            ++index_;
            ++digits;
        }
        if (digits == 0) {
            return false;
        }
        if (index_ < text_.size() && (text_[index_] == 'e' || text_[index_] == 'E')) {
            ++index_;
            if (index_ < text_.size() && (text_[index_] == '+' || text_[index_] == '-')) {
                ++index_;
            }
            while (index_ < text_.size() && text_[index_] >= '0' && text_[index_] <= '9') {
                ++index_;
            }
        }
        const std::string token = text_.substr(start, index_ - start);
        char* end = nullptr;
        value = std::strtod(token.c_str(), &end);
        // "1e999" 会得到 inf：SVG 路径来自编译期嵌入的光标图形，
        // 一旦出现非有限值，后续几何计算与栅格化全是无意义结果，这里直接判非法。
        return end != token.c_str() && std::isfinite(value);
    }

private:
    const std::string& text_;
    std::size_t index_ = 0;
};

inline void updateBounds(SvgPath& path, float x, float y) {
    path.minX = std::min(path.minX, x);
    path.minY = std::min(path.minY, y);
    path.maxX = std::max(path.maxX, x);
    path.maxY = std::max(path.maxY, y);
}

inline void sampleCubic(SvgPath& path, float x0, float y0, float x1, float y1, float x2,
                        float y2, float x3, float y3) {
    // 32 段足够让包围盒贴近真实曲线；只用于取景与缩放，不影响绘制精度。
    for (int i = 0; i <= 32; ++i) {
        const float t = static_cast<float>(i) / 32.0f;
        const float u = 1.0f - t;
        const float x = u * u * u * x0 + 3.0f * u * u * t * x1 + 3.0f * u * t * t * x2 + t * t * t * x3;
        const float y = u * u * u * y0 + 3.0f * u * u * t * y1 + 3.0f * u * t * t * y2 + t * t * t * y3;
        updateBounds(path, x, y);
    }
}

inline void sampleQuad(SvgPath& path, float x0, float y0, float cx, float cy, float x1, float y1) {
    for (int i = 0; i <= 24; ++i) {
        const float t = static_cast<float>(i) / 24.0f;
        const float u = 1.0f - t;
        const float x = u * u * x0 + 2.0f * u * t * cx + t * t * x1;
        const float y = u * u * y0 + 2.0f * u * t * cy + t * t * y1;
        updateBounds(path, x, y);
    }
}

}  // namespace svg_detail

inline bool parseSvgPath(const std::string& data, SvgPath& out, std::string& error) {
    svg_detail::Lexer lexer(data);
    char command = '\0';
    double x = 0.0;
    double y = 0.0;
    double startX = 0.0;
    double startY = 0.0;
    double lastControlX = 0.0;
    double lastControlY = 0.0;
    char lastCommand = '\0';

    out.commands.clear();
    out.minX = out.minY = 1.0e9f;
    out.maxX = out.maxY = -1.0e9f;

    while (!lexer.atEnd()) {
        lexer.skipSeparators();
        if (lexer.atEnd()) {
            break;
        }

        const char current = lexer.peek();
        const bool isLetter = (current >= 'A' && current <= 'Z') || (current >= 'a' && current <= 'z');
        if (isLetter) {
            command = current;
            lexer.take();
        } else if (command == '\0' || command == 'Z' || command == 'z') {
            error = "SVG 路径格式不正确：缺少命令";
            return false;
        }

        switch (command) {
            case 'M':
            case 'm': {
                const bool relative = command == 'm';
                double dx = 0.0;
                double dy = 0.0;
                if (!lexer.readNumber(dx) || !lexer.readNumber(dy)) {
                    error = "SVG 路径中的 M 缺少坐标";
                    return false;
                }
                x = relative ? x + dx : dx;
                y = relative ? y + dy : dy;
                startX = x;
                startY = y;
                out.commands.push_back(SvgCommand{SvgCommand::Kind::Move, 0, 0, 0, 0,
                                                  static_cast<float>(x), static_cast<float>(y)});
                svg_detail::updateBounds(out, static_cast<float>(x), static_cast<float>(y));
                command = relative ? 'l' : 'L';
                break;
            }
            case 'L':
            case 'l': {
                const bool relative = command == 'l';
                double dx = 0.0;
                double dy = 0.0;
                if (!lexer.readNumber(dx) || !lexer.readNumber(dy)) {
                    error = "SVG 路径中的 L 缺少坐标";
                    return false;
                }
                x = relative ? x + dx : dx;
                y = relative ? y + dy : dy;
                out.commands.push_back(SvgCommand{SvgCommand::Kind::Line, 0, 0, 0, 0,
                                                  static_cast<float>(x), static_cast<float>(y)});
                svg_detail::updateBounds(out, static_cast<float>(x), static_cast<float>(y));
                break;
            }
            case 'H':
            case 'h': {
                double value = 0.0;
                if (!lexer.readNumber(value)) {
                    error = "SVG 路径中的 H 缺少坐标";
                    return false;
                }
                x = (command == 'h') ? x + value : value;
                out.commands.push_back(SvgCommand{SvgCommand::Kind::Line, 0, 0, 0, 0,
                                                  static_cast<float>(x), static_cast<float>(y)});
                svg_detail::updateBounds(out, static_cast<float>(x), static_cast<float>(y));
                break;
            }
            case 'V':
            case 'v': {
                double value = 0.0;
                if (!lexer.readNumber(value)) {
                    error = "SVG 路径中的 V 缺少坐标";
                    return false;
                }
                y = (command == 'v') ? y + value : value;
                out.commands.push_back(SvgCommand{SvgCommand::Kind::Line, 0, 0, 0, 0,
                                                  static_cast<float>(x), static_cast<float>(y)});
                svg_detail::updateBounds(out, static_cast<float>(x), static_cast<float>(y));
                break;
            }
            case 'C':
            case 'c': {
                const bool relative = command == 'c';
                double x1 = 0.0, y1 = 0.0, x2 = 0.0, y2 = 0.0, ex = 0.0, ey = 0.0;
                if (!lexer.readNumber(x1) || !lexer.readNumber(y1) || !lexer.readNumber(x2) ||
                    !lexer.readNumber(y2) || !lexer.readNumber(ex) || !lexer.readNumber(ey)) {
                    error = "SVG 路径中的 C 缺少控制点";
                    return false;
                }
                if (relative) {
                    x1 += x; y1 += y;
                    x2 += x; y2 += y;
                    ex += x; ey += y;
                }
                out.commands.push_back(SvgCommand{SvgCommand::Kind::Cubic,
                                                  static_cast<float>(x1), static_cast<float>(y1),
                                                  static_cast<float>(x2), static_cast<float>(y2),
                                                  static_cast<float>(ex), static_cast<float>(ey)});
                svg_detail::sampleCubic(out, static_cast<float>(x), static_cast<float>(y),
                                        static_cast<float>(x1), static_cast<float>(y1),
                                        static_cast<float>(x2), static_cast<float>(y2),
                                        static_cast<float>(ex), static_cast<float>(ey));
                lastControlX = x2;
                lastControlY = y2;
                x = ex;
                y = ey;
                break;
            }
            case 'S':
            case 's': {
                const bool relative = command == 's';
                const bool hasPrevious = lastCommand == 'C' || lastCommand == 'c' ||
                                         lastCommand == 'S' || lastCommand == 's';
                double x1 = hasPrevious ? 2.0 * x - lastControlX : x;
                double y1 = hasPrevious ? 2.0 * y - lastControlY : y;
                double x2 = 0.0, y2 = 0.0, ex = 0.0, ey = 0.0;
                if (!lexer.readNumber(x2) || !lexer.readNumber(y2) || !lexer.readNumber(ex) ||
                    !lexer.readNumber(ey)) {
                    error = "SVG 路径中的 S 缺少控制点";
                    return false;
                }
                if (relative) {
                    x1 += x; y1 += y;
                    x2 += x; y2 += y;
                    ex += x; ey += y;
                }
                out.commands.push_back(SvgCommand{SvgCommand::Kind::Cubic,
                                                  static_cast<float>(x1), static_cast<float>(y1),
                                                  static_cast<float>(x2), static_cast<float>(y2),
                                                  static_cast<float>(ex), static_cast<float>(ey)});
                svg_detail::sampleCubic(out, static_cast<float>(x), static_cast<float>(y),
                                        static_cast<float>(x1), static_cast<float>(y1),
                                        static_cast<float>(x2), static_cast<float>(y2),
                                        static_cast<float>(ex), static_cast<float>(ey));
                lastControlX = x2;
                lastControlY = y2;
                x = ex;
                y = ey;
                break;
            }
            case 'Q':
            case 'q': {
                const bool relative = command == 'q';
                double cx = 0.0, cy = 0.0, ex = 0.0, ey = 0.0;
                if (!lexer.readNumber(cx) || !lexer.readNumber(cy) || !lexer.readNumber(ex) ||
                    !lexer.readNumber(ey)) {
                    error = "SVG 路径中的 Q 缺少控制点";
                    return false;
                }
                if (relative) {
                    cx += x; cy += y;
                    ex += x; ey += y;
                }
                out.commands.push_back(SvgCommand{SvgCommand::Kind::Quad,
                                                  static_cast<float>(cx), static_cast<float>(cy),
                                                  0, 0,
                                                  static_cast<float>(ex), static_cast<float>(ey)});
                svg_detail::sampleQuad(out, static_cast<float>(x), static_cast<float>(y),
                                       static_cast<float>(cx), static_cast<float>(cy),
                                       static_cast<float>(ex), static_cast<float>(ey));
                lastControlX = cx;
                lastControlY = cy;
                x = ex;
                y = ey;
                break;
            }
            case 'T':
            case 't': {
                const bool relative = command == 't';
                const bool hasPrevious = lastCommand == 'Q' || lastCommand == 'q' ||
                                         lastCommand == 'T' || lastCommand == 't';
                const double cx = hasPrevious ? 2.0 * x - lastControlX : x;
                const double cy = hasPrevious ? 2.0 * y - lastControlY : y;
                double ex = 0.0;
                double ey = 0.0;
                if (!lexer.readNumber(ex) || !lexer.readNumber(ey)) {
                    error = "SVG 路径中的 T 缺少坐标";
                    return false;
                }
                if (relative) {
                    ex += x; ey += y;
                }
                out.commands.push_back(SvgCommand{SvgCommand::Kind::Quad,
                                                  static_cast<float>(cx), static_cast<float>(cy),
                                                  0, 0,
                                                  static_cast<float>(ex), static_cast<float>(ey)});
                svg_detail::sampleQuad(out, static_cast<float>(x), static_cast<float>(y),
                                       static_cast<float>(cx), static_cast<float>(cy),
                                       static_cast<float>(ex), static_cast<float>(ey));
                lastControlX = cx;
                lastControlY = cy;
                x = ex;
                y = ey;
                break;
            }
            case 'Z':
            case 'z':
                out.commands.push_back(
                    SvgCommand{SvgCommand::Kind::Close, 0, 0, 0, 0, 0, 0});
                x = startX;
                y = startY;
                break;
            case 'A':
            case 'a':
                error = "SVG 路径包含不支持的命令 A/a（弧线）";
                return false;
            default:
                error = std::string("SVG 路径包含未知命令：") + command;
                return false;
        }

        lastCommand = command;

    }

    if (out.commands.empty()) {
        error = "SVG 路径为空";
        return false;
    }
    if (out.minX > out.maxX) {
        error = "无法计算 SVG 路径包围盒";
        return false;
    }
    return true;
}
