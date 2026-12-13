//! 极简 JSON 解析器：只覆盖脚本需要的子集。
//!
//! 刻意不引第三方库：原型的卖点就是"不打包任何运行时/大依赖"。
//! 支持对象、数组、字符串（含 \uXXXX 与代理对）、数字、true/false/null。

#pragma once

#include <cmath>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace gjson {

struct Value {
    enum class Kind { Null, Boolean, Number, String, Array, Object };

    Kind kind = Kind::Null;
    bool boolean = false;
    double number = 0.0;
    std::string text;
    std::vector<Value> items;
    std::vector<std::pair<std::string, Value>> members;

    const Value* find(const char* key) const {
        for (const auto& member : members) {
            if (member.first == key) {
                return &member.second;
            }
        }
        return nullptr;
    }
};

class Parser {
public:
    explicit Parser(const std::string& text) : text_(text) {}

    bool parse(Value& out, std::string& error) {
        // 兼容 UTF-8 BOM。
        if (text_.size() >= 3 && static_cast<unsigned char>(text_[0]) == 0xEF &&
            static_cast<unsigned char>(text_[1]) == 0xBB &&
            static_cast<unsigned char>(text_[2]) == 0xBF) {
            index_ = 3;
        }
        skipSpace();
        if (!parseValue(out, 0)) {
            error = error_;
            return false;
        }
        skipSpace();
        if (index_ != text_.size()) {
            error = "JSON 解析失败：根值之后还有多余内容";
            return false;
        }
        return true;
    }

private:
    bool fail(const std::string& message) {
        error_ = "JSON 解析失败（位置 " + std::to_string(index_) + "）：" + message;
        return false;
    }

    void skipSpace() {
        while (index_ < text_.size()) {
            const char c = text_[index_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++index_;
            } else {
                break;
            }
        }
    }

    bool match(const char* literal) {
        const std::string word(literal);
        if (text_.compare(index_, word.size(), word) != 0) {
            return false;
        }
        index_ += word.size();
        return true;
    }

    bool parseValue(Value& out, int depth) {
        if (depth > 64) {
            return fail("嵌套层级过深");
        }
        skipSpace();
        if (index_ >= text_.size()) {
            return fail("意外的文件结尾");
        }
        switch (text_[index_]) {
            case '{':
                return parseObject(out, depth);
            case '[':
                return parseArray(out, depth);
            case '"':
                out.kind = Value::Kind::String;
                return parseString(out.text);
            case 't':
                if (match("true")) {
                    out.kind = Value::Kind::Boolean;
                    out.boolean = true;
                    return true;
                }
                return fail("期望 true");
            case 'f':
                if (match("false")) {
                    out.kind = Value::Kind::Boolean;
                    out.boolean = false;
                    return true;
                }
                return fail("期望 false");
            case 'n':
                if (match("null")) {
                    out.kind = Value::Kind::Null;
                    return true;
                }
                return fail("期望 null");
            default:
                return parseNumber(out);
        }
    }

    bool parseNumber(Value& out) {
        const std::size_t start = index_;
        while (index_ < text_.size()) {
            const char c = text_[index_];
            if ((c >= '0' && c <= '9') || c == '-' || c == '+' || c == '.' || c == 'e' ||
                c == 'E') {
                ++index_;
            } else {
                break;
            }
        }
        if (index_ == start) {
            return fail("期望数字");
        }
        const std::string token = text_.substr(start, index_ - start);
        char* end = nullptr;
        const double value = std::strtod(token.c_str(), &end);
        if (end == token.c_str() || *end != '\0') {
            index_ = start;
            return fail("无法解析数字");
        }
        // P2-1：strtod 遇到 1e999 这类超出 double 可表示范围的写法会返回 ±inf 且不报错；
        // 若原样接受，numberOr 会把它当普通数值带走，最终在窄化为 int 处触发未定义行为。
        // 因此解析阶段就拒绝非有限结果，文案回显原始写法并带上下文位置，便于定位。
        if (!std::isfinite(value)) {
            index_ = start;
            const std::string shown = token.size() <= 32 ? token : token.substr(0, 32) + "…";
            return fail("数字越界（超出可表示范围，非有限值）：" + shown);
        }
        out.kind = Value::Kind::Number;
        out.number = value;
        return true;
    }

    bool parseString(std::string& out) {
        ++index_;  // 跳过起始引号
        while (index_ < text_.size()) {
            const unsigned char c = static_cast<unsigned char>(text_[index_++]);
            if (c == '"') {
                return true;
            }
            if (c == '\\') {
                if (index_ >= text_.size()) {
                    return fail("转义序列不完整");
                }
                const char escaped = text_[index_++];
                switch (escaped) {
                    case '"': out.push_back('"'); break;
                    case '\\': out.push_back('\\'); break;
                    case '/': out.push_back('/'); break;
                    case 'b': out.push_back('\b'); break;
                    case 'f': out.push_back('\f'); break;
                    case 'n': out.push_back('\n'); break;
                    case 'r': out.push_back('\r'); break;
                    case 't': out.push_back('\t'); break;
                    case 'u': {
                        unsigned int code = 0;
                        if (!readHex4(code)) {
                            return fail("\\u 后需要 4 位十六进制");
                        }
                        if (code >= 0xD800 && code <= 0xDBFF) {
                            // 高代理：必须紧跟一个低代理。
                            if (index_ + 1 >= text_.size() || text_[index_] != '\\' ||
                                text_[index_ + 1] != 'u') {
                                return fail("UTF-16 代理对不完整");
                            }
                            index_ += 2;
                            unsigned int low = 0;
                            if (!readHex4(low) || low < 0xDC00 || low > 0xDFFF) {
                                return fail("UTF-16 低代理无效");
                            }
                            code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
                        } else if (code >= 0xDC00 && code <= 0xDFFF) {
                            return fail("孤立的 UTF-16 低代理");
                        }
                        appendUtf8(out, code);
                        break;
                    }
                    default:
                        return fail("未知转义字符");
                }
                continue;
            }
            if (c < 0x20) {
                return fail("字符串包含控制字符");
            }
            out.push_back(static_cast<char>(c));
        }
        return fail("字符串未闭合");
    }

    bool readHex4(unsigned int& value) {
        if (index_ + 4 > text_.size()) {
            return false;
        }
        value = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = text_[index_++];
            value <<= 4;
            if (c >= '0' && c <= '9') {
                value |= static_cast<unsigned int>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                value |= static_cast<unsigned int>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                value |= static_cast<unsigned int>(c - 'A' + 10);
            } else {
                return false;
            }
        }
        return true;
    }

    static void appendUtf8(std::string& out, unsigned int code) {
        if (code <= 0x7F) {
            out.push_back(static_cast<char>(code));
        } else if (code <= 0x7FF) {
            out.push_back(static_cast<char>(0xC0 | (code >> 6)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        } else if (code <= 0xFFFF) {
            out.push_back(static_cast<char>(0xE0 | (code >> 12)));
            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        } else {
            out.push_back(static_cast<char>(0xF0 | (code >> 18)));
            out.push_back(static_cast<char>(0x80 | ((code >> 12) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | ((code >> 6) & 0x3F)));
            out.push_back(static_cast<char>(0x80 | (code & 0x3F)));
        }
    }

    bool parseArray(Value& out, int depth) {
        out.kind = Value::Kind::Array;
        ++index_;  // '['
        skipSpace();
        if (index_ < text_.size() && text_[index_] == ']') {
            ++index_;
            return true;
        }
        while (true) {
            Value item;
            if (!parseValue(item, depth + 1)) {
                return false;
            }
            out.items.push_back(std::move(item));
            skipSpace();
            if (index_ >= text_.size()) {
                return fail("数组未闭合");
            }
            if (text_[index_] == ',') {
                ++index_;
                continue;
            }
            if (text_[index_] == ']') {
                ++index_;
                return true;
            }
            return fail("数组元素之间期望逗号");
        }
    }

    bool parseObject(Value& out, int depth) {
        out.kind = Value::Kind::Object;
        ++index_;  // '{'
        skipSpace();
        if (index_ < text_.size() && text_[index_] == '}') {
            ++index_;
            return true;
        }
        while (true) {
            skipSpace();
            if (index_ >= text_.size() || text_[index_] != '"') {
                return fail("对象键需要字符串");
            }
            std::string key;
            if (!parseString(key)) {
                return false;
            }
            skipSpace();
            if (index_ >= text_.size() || text_[index_] != ':') {
                return fail("对象键之后期望冒号");
            }
            ++index_;
            Value value;
            if (!parseValue(value, depth + 1)) {
                return false;
            }
            out.members.emplace_back(std::move(key), std::move(value));
            skipSpace();
            if (index_ >= text_.size()) {
                return fail("对象未闭合");
            }
            if (text_[index_] == ',') {
                ++index_;
                continue;
            }
            if (text_[index_] == '}') {
                ++index_;
                return true;
            }
            return fail("对象成员之间期望逗号");
        }
    }

    const std::string& text_;
    std::size_t index_ = 0;
    std::string error_;
};

}  // namespace gjson
