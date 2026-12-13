#include "script.h"
#include "colors.h"
#include "defaults_json.inc"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <map>
#include <random>
#include <sstream>

namespace {

double bezierValue(double p1, double p2, double u) {
    const double v = 1.0 - u;
    return 3.0 * v * v * u * p1 + 3.0 * v * u * u * p2 + u * u * u;
}

double bezierSlope(double p1, double p2, double u) {
    const double v = 1.0 - u;
    return 3.0 * v * v * p1 + 6.0 * v * u * (p2 - p1) + 3.0 * u * u * (1.0 - p2);
}

double evalCubicBezier(double x1, double y1, double x2, double y2, double t) {
    t = std::clamp(t, 0.0, 1.0);
    if (t <= 0.0) {
        return 0.0;
    }
    if (t >= 1.0) {
        return 1.0;
    }

    // 先牛顿迭代；控制点极端时用二分兜底，保证稳定。
    double u = t;
    for (int i = 0; i < 8; ++i) {
        const double x = bezierValue(x1, x2, u) - t;
        if (std::fabs(x) < 1e-6) {
            return bezierValue(y1, y2, u);
        }
        const double slope = bezierSlope(x1, x2, u);
        if (std::fabs(slope) < 1e-6) {
            break;
        }
        u = std::clamp(u - x / slope, 0.0, 1.0);
    }

    double low = 0.0;
    double high = 1.0;
    for (int i = 0; i < 24; ++i) {
        u = (low + high) / 2.0;
        const double x = bezierValue(x1, x2, u);
        if (x < t) {
            low = u;
        } else {
            high = u;
        }
    }
    return bezierValue(y1, y2, (low + high) / 2.0);
}

const gjson::Value* get(const gjson::Value& object, const char* key) {
    return object.find(key);
}

/// 读取可选数值：非有限值（如 1e999）已在 gjson::Parser 解析阶段被拒绝（见 src/json.h parseNumber），
/// 这里只区分类型与缺省；需要上下界的字段必须走 numberInRange，不要用本函数兜底。
double numberOr(const gjson::Value& object, const char* key, double fallback) {
    const gjson::Value* value = get(object, key);
    return value != nullptr && value->kind == gjson::Value::Kind::Number ? value->number : fallback;
}

bool booleanOr(const gjson::Value& object, const char* key, bool fallback) {
    const gjson::Value* value = get(object, key);
    return value != nullptr && value->kind == gjson::Value::Kind::Boolean ? value->boolean : fallback;
}

std::string stringOr(const gjson::Value& object, const char* key, const std::string& fallback) {
    const gjson::Value* value = get(object, key);
    return value != nullptr && value->kind == gjson::Value::Kind::String ? value->text : fallback;
}

// P1-9：坐标与时长必须带上下界，否则 1e10 这类数值能通过 floor(n)==n 的类型校验，
// 再在 static_cast<int> 处窄化为未定义行为。上界依据：虚拟屏幕物理坐标不可能超过 ±100000；
// 单步时长沿用 schema 的 60 秒上限，等待沿用 10 分钟上限。改动必须与 schema 同步。
constexpr int kCoordinateLimit = 100000;
constexpr int kScrollWheelLimit = 100;  // 与 schema scrollStep 的 dx/dy 上限（格）一致。
constexpr double kMaxStepDurationMs = 60000.0;
constexpr double kMaxWaitMs = 600000.0;
constexpr double kMaxColorSeed = 4294967295.0;

/// 统一的越界错误文案：字段 + 允许范围 + 实际值，保证错误可定位。
bool rangeError(const std::string& field, double value, double minimum, double maximum, std::string& error) {
    std::ostringstream stream;
    stream << field << " 超出允许范围 [" << minimum << ", " << maximum << "]，实际值 " << value;
    error = stream.str();
    return false;
}

/// 校验一个已确认存在的数值节点；非数字或越界都拒绝（不静默 clamp）。
bool numberInRange(const gjson::Value& value, const std::string& field, double minimum, double maximum,
                   double& out, std::string& error) {
    if (value.kind != gjson::Value::Kind::Number) {
        error = field + " 必须是数字";
        return false;
    }
    if (!std::isfinite(value.number) || value.number < minimum || value.number > maximum) {
        return rangeError(field, value.number, minimum, maximum, error);
    }
    out = value.number;
    return true;
}

/// 读取对象中的可选数值：缺失或类型不符时保留 fallback（与 numberOr 行为一致），存在则必须落在范围内。
bool numberInRange(const gjson::Value& object, const char* key, const std::string& field, double minimum,
                   double maximum, double fallback, double& out, std::string& error) {
    const gjson::Value* value = get(object, key);
    if (value == nullptr || value->kind != gjson::Value::Kind::Number) {
        out = fallback;
        return true;
    }
    return numberInRange(*value, field, minimum, maximum, out, error);
}

/// 整数型字段不得带小数：Schema 的 integer 已拒绝 1.5，但解析层同样要兜底，
/// 否则绕过 Schema 直接调用 parseScript 的入口会把 1.5 静默截断成 1。
bool requireIntegral(double value, const std::string& field, std::string& error) {
    if (std::floor(value) != value) {
        error = field + " 必须是整数";
        return false;
    }
    return true;
}

/// 读取带上下界的整数：先按 double 校验，再安全收窄为 int，避免越界窄化 UB。
bool intInRange(const gjson::Value& object, const char* key, const std::string& field, int minimum, int maximum,
                int fallback, int& out, std::string& error) {
    double value = 0.0;
    if (!numberInRange(object, key, field, static_cast<double>(minimum), static_cast<double>(maximum),
                       static_cast<double>(fallback), value, error)) {
        return false;
    }
    if (!requireIntegral(value, field, error)) {
        return false;
    }
    out = static_cast<int>(value);
    return true;
}

/// 读取 [x, y] 形式的整数坐标点，两个分量都必须落在 ±kCoordinateLimit 内。
bool pointInRange(const gjson::Value& value, const std::string& field, PointI& out, std::string& error) {
    if (value.kind != gjson::Value::Kind::Array || value.items.size() != 2) {
        error = field + " 必须是 [x, y] 数组";
        return false;
    }
    double x = 0.0;
    double y = 0.0;
    if (!numberInRange(value.items[0], field + "[0]", -kCoordinateLimit, kCoordinateLimit, x, error) ||
        !numberInRange(value.items[1], field + "[1]", -kCoordinateLimit, kCoordinateLimit, y, error)) {
        return false;
    }
    if (!requireIntegral(x, field + "[0]", error) || !requireIntegral(y, field + "[1]", error)) {
        return false;
    }
    out.x = static_cast<int>(x);
    out.y = static_cast<int>(y);
    return true;
}

bool parsePreset(const std::string& name, EasingPreset& out) {
    if (name == "linear") out = EasingPreset::Linear;
    else if (name == "easeInQuad") out = EasingPreset::EaseInQuad;
    else if (name == "easeOutQuad") out = EasingPreset::EaseOutQuad;
    else if (name == "easeInOutQuad") out = EasingPreset::EaseInOutQuad;
    else if (name == "easeInCubic") out = EasingPreset::EaseInCubic;
    else if (name == "easeOutCubic") out = EasingPreset::EaseOutCubic;
    else if (name == "easeInOutCubic") out = EasingPreset::EaseInOutCubic;
    else if (name == "easeInOutSine") out = EasingPreset::EaseInOutSine;
    else return false;
    return true;
}

bool parseEasing(const gjson::Value& value, Easing& out, std::string& error) {
    if (value.kind == gjson::Value::Kind::String) {
        if (!parsePreset(value.text, out.preset)) {
            error = "未知缓动 `" + value.text + "`";
            return false;
        }
        out.custom = false;
        return true;
    }
    if (value.kind == gjson::Value::Kind::Object) {
        const gjson::Value* points = get(value, "points");
        if (points == nullptr || points->kind != gjson::Value::Kind::Array ||
            points->items.size() != 4) {
            error = "cubicBezier 需要 4 个控制点";
            return false;
        }
        out.custom = true;
        out.x1 = points->items[0].number;
        out.y1 = points->items[1].number;
        out.x2 = points->items[2].number;
        out.y2 = points->items[3].number;
        return true;
    }
    error = "easing 必须是预设名称或 cubicBezier 对象";
    return false;
}

bool parseTarget(const gjson::Value& value, TargetSelector& out, std::string& error) {
    const std::string by = stringOr(value, "by", "");
    if (by == "automationId") {
        out.by = TargetBy::AutomationId;
    } else if (by == "name") {
        out.by = TargetBy::Name;
    } else if (by == "selector") {
        out.by = TargetBy::Selector;
    } else {
        error = "target.by 只能是 automationId / name / selector";
        return false;
    }
    out.value = stringOr(value, "value", "");
    out.window = stringOr(value, "window", "");
    return true;
}

gjson::Value mergeOptions(gjson::Value base, const gjson::Value& overrides) {
    for (const auto& [name, value] : overrides.members) {
        auto found = std::find_if(base.members.begin(), base.members.end(),
            [&](const auto& item) { return item.first == name; });
        if (found == base.members.end()) base.members.emplace_back(name, value);
        else if (name == "cursor" || name == "autoMouse" || name == "animations" || name == "automationNotice" || name == "keyOverlay" || name == "swarm") found->second = mergeOptions(found->second, value);
        else found->second = value;
    }
    return base;
}

bool readTextFile(const std::string& path, std::string& text, std::string& error) {
    std::ifstream input(std::filesystem::path(utf8ToWide(path)), std::ios::binary);
    if (!input) {
        error = "无法读取默认配置：" + path;
        return false;
    }
    text.assign((std::istreambuf_iterator<char>(input)), std::istreambuf_iterator<char>());
    return true;
}

bool parseDefaultsDocument(const std::string& text, gjson::Value& document,
                           std::string& error) {
    if (!gjson::Parser(text).parse(document, error)) {
        return false;
    }
    if (document.kind != gjson::Value::Kind::Object) {
        error = "默认配置根值必须是对象";
        return false;
    }
    int optionsCount = 0;
    for (const auto& [name, value] : document.members) {
        if (name != "options") {
            error = "默认配置只允许包含 options";
            return false;
        }
        ++optionsCount;
        if (value.kind != gjson::Value::Kind::Object) {
            error = "默认配置 options 必须是对象";
            return false;
        }
    }
    if (optionsCount != 1) {
        error = "默认配置必须包含唯一的 options";
        return false;
    }

    gjson::Value script;
    script.kind = gjson::Value::Kind::Object;
    gjson::Value version;
    version.kind = gjson::Value::Kind::Number;
    version.number = 1;
    script.members.emplace_back("version", std::move(version));
    script.members.emplace_back("options", *document.find("options"));
    gjson::Value steps;
    steps.kind = gjson::Value::Kind::Array;
    gjson::Value wait;
    wait.kind = gjson::Value::Kind::Object;
    gjson::Value action;
    action.kind = gjson::Value::Kind::String;
    action.text = "wait";
    wait.members.emplace_back("action", std::move(action));
    steps.items.push_back(std::move(wait));
    script.members.emplace_back("steps", std::move(steps));

    std::vector<SchemaIssue> issues;
    validateWithSchema(script, issues);
    for (const SchemaIssue& issue : issues) {
        if (issue.error) {
            error = issue.path + "：" + issue.message;
            return false;
        }
    }
    return true;
}

bool localDefaultsPath(std::string& path) {
    wchar_t buffer[32768];
    const DWORD length = GetEnvironmentVariableW(L"LOCALAPPDATA", buffer,
                                                  static_cast<DWORD>(std::size(buffer)));
    if (length == 0 || length >= std::size(buffer)) {
        return false;
    }
    std::filesystem::path result(buffer);
    result /= L"GSimmouse";
    result /= L"defaults.json";
    path = wideToUtf8(result.wstring());
    return true;
}

bool loadConfiguredDefaults(gjson::Value& document, std::string& error) {
    gjson::Value embedded;
    if (!parseDefaultsDocument(kEmbeddedDefaultsJson, embedded, error)) {
        error = "内嵌默认配置无效：" + error;
        return false;
    }
    document = embedded;

    std::string overridePath;
    if (!localDefaultsPath(overridePath)) {
        return true;
    }
    std::error_code filesystemError;
    const bool exists = std::filesystem::exists(utf8ToWide(overridePath), filesystemError);
    if (filesystemError) {
        error = "无法检查用户默认配置：" + filesystemError.message();
        return false;
    }
    if (!exists) return true;
    std::string text;
    if (!readTextFile(overridePath, text, error)) {
        return false;
    }
    gjson::Value overrides;
    if (!parseDefaultsDocument(text, overrides, error)) {
        error = "用户默认配置无效（" + overridePath + "）：" + error;
        return false;
    }
    document.members.front().second =
        mergeOptions(document.members.front().second, *overrides.find("options"));
    return true;
}

void appendJsonString(const std::string& value, std::ostringstream& output) {
    output << '"';
    for (const unsigned char byte : value) {
        switch (byte) {
            case '"': output << "\\\""; break;
            case '\\': output << "\\\\"; break;
            case '\b': output << "\\b"; break;
            case '\f': output << "\\f"; break;
            case '\n': output << "\\n"; break;
            case '\r': output << "\\r"; break;
            case '\t': output << "\\t"; break;
            default:
                if (byte < 0x20) {
                    output << "\\u" << std::hex << std::setw(4) << std::setfill('0')
                           << static_cast<int>(byte) << std::dec << std::setfill(' ');
                } else {
                    output << static_cast<char>(byte);
                }
        }
    }
    output << '"';
}

void appendIndent(std::ostringstream& output, int depth) {
    output << std::string(static_cast<std::size_t>(depth * 2), ' ');
}

void appendJson(const gjson::Value& value, std::ostringstream& output, int depth) {
    switch (value.kind) {
        case gjson::Value::Kind::Null:
            output << "null";
            break;
        case gjson::Value::Kind::Boolean:
            output << (value.boolean ? "true" : "false");
            break;
        case gjson::Value::Kind::Number:
            output << std::setprecision(15) << value.number;
            break;
        case gjson::Value::Kind::String:
            appendJsonString(value.text, output);
            break;
        case gjson::Value::Kind::Array:
            output << '[';
            for (std::size_t i = 0; i < value.items.size(); ++i) {
                if (i != 0) output << ", ";
                appendJson(value.items[i], output, depth);
            }
            output << ']';
            break;
        case gjson::Value::Kind::Object:
            output << "{";
            if (!value.members.empty()) output << '\n';
            for (std::size_t i = 0; i < value.members.size(); ++i) {
                appendIndent(output, depth + 1);
                appendJsonString(value.members[i].first, output);
                output << ": ";
                appendJson(value.members[i].second, output, depth + 1);
                output << (i + 1 == value.members.size() ? "\n" : ",\n");
            }
            if (!value.members.empty()) appendIndent(output, depth);
            output << '}';
            break;
    }
}

}  // namespace

const std::string& embeddedDefaultsJson() {
    static const std::string value(kEmbeddedDefaultsJson);
    return value;
}

DefaultsResult effectiveDefaultsJson(std::string& json, std::string& error) {
    gjson::Value document;
    if (!loadConfiguredDefaults(document, error)) {
        return DefaultsResult::Invalid;
    }
    std::ostringstream output;
    appendJson(document, output, 0);
    output << '\n';
    json = output.str();
    return DefaultsResult::Success;
}

DefaultsResult defaultsOverridePath(std::string& path, std::string& error) {
    if (!localDefaultsPath(path)) {
        error = "无法确定 LOCALAPPDATA，不能定位用户默认配置";
        return DefaultsResult::Environment;
    }
    return DefaultsResult::Success;
}

DefaultsResult importDefaultsOverride(const std::string& sourcePath, std::string& error) {
    std::string text;
    if (!readTextFile(sourcePath, text, error)) {
        return DefaultsResult::Environment;
    }
    gjson::Value document;
    if (!parseDefaultsDocument(text, document, error)) {
        return DefaultsResult::Invalid;
    }

    std::string destination;
    if (defaultsOverridePath(destination, error) != DefaultsResult::Success) {
        return DefaultsResult::Environment;
    }
    std::error_code filesystemError;
    const std::filesystem::path destinationPath(utf8ToWide(destination));
    std::filesystem::create_directories(destinationPath.parent_path(), filesystemError);
    if (filesystemError) {
        error = "无法创建用户配置目录：" + filesystemError.message();
        return DefaultsResult::Environment;
    }

    const std::filesystem::path temporary = destinationPath.wstring() + L".tmp";
    {
        std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
        if (!output) {
            error = "无法写入用户默认配置临时文件";
            return DefaultsResult::Environment;
        }
        output.write(text.data(), static_cast<std::streamsize>(text.size()));
        output.flush();
        if (!output) {
            error = "写入用户默认配置失败";
            return DefaultsResult::Environment;
        }
    }
    if (!MoveFileExW(temporary.c_str(), destinationPath.c_str(),
                     MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        error = "替换用户默认配置失败，Windows 错误码 " +
                std::to_string(GetLastError());
        DeleteFileW(temporary.c_str());
        return DefaultsResult::Environment;
    }
    return DefaultsResult::Success;
}

DefaultsResult resetDefaultsOverride(std::string& error) {
    std::string path;
    if (defaultsOverridePath(path, error) != DefaultsResult::Success) {
        return DefaultsResult::Environment;
    }
    const std::wstring widePath = utf8ToWide(path);
    if (DeleteFileW(widePath.c_str())) {
        return DefaultsResult::Success;
    }
    const DWORD code = GetLastError();
    if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND) {
        return DefaultsResult::Success;
    }
    error = "删除用户默认配置失败，Windows 错误码 " + std::to_string(code);
    return DefaultsResult::Environment;
}

double Easing::evaluate(double t) const {
    t = std::clamp(t, 0.0, 1.0);
    if (custom) {
        return evalCubicBezier(x1, y1, x2, y2, t);
    }
    switch (preset) {
        case EasingPreset::Linear: return t;
        case EasingPreset::EaseInQuad: return t * t;
        case EasingPreset::EaseOutQuad: return 1.0 - (1.0 - t) * (1.0 - t);
        case EasingPreset::EaseInOutQuad:
            return t < 0.5 ? 2.0 * t * t : 1.0 - std::pow(-2.0 * t + 2.0, 2.0) / 2.0;
        case EasingPreset::EaseInCubic: return t * t * t;
        case EasingPreset::EaseOutCubic: return 1.0 - std::pow(1.0 - t, 3.0);
        case EasingPreset::EaseInOutCubic:
            return t < 0.5 ? 4.0 * t * t * t : 1.0 - std::pow(-2.0 * t + 2.0, 3.0) / 2.0;
        case EasingPreset::EaseInOutSine:
            return -(std::cos(3.14159265358979323846 * t) - 1.0) / 2.0;
    }
    return t;
}

const char* backendName(BackendKind backend) {
    switch (backend) {
        case BackendKind::Auto: return "auto";
        case BackendKind::Wm: return "wm";
        case BackendKind::Uia: return "uia";
        case BackendKind::Cdp: return "cdp";
        case BackendKind::Physical: return "physical";
    }
    return "auto";
}

const char* buttonName(MouseButton button) {
    switch (button) {
        case MouseButton::Left: return "left";
        case MouseButton::Right: return "right";
        case MouseButton::Middle: return "middle";
    }
    return "left";
}

const char* easingName(const Easing& easing) {
    if (easing.custom) {
        return "cubicBezier";
    }
    switch (easing.preset) {
        case EasingPreset::Linear: return "linear";
        case EasingPreset::EaseInQuad: return "easeInQuad";
        case EasingPreset::EaseOutQuad: return "easeOutQuad";
        case EasingPreset::EaseInOutQuad: return "easeInOutQuad";
        case EasingPreset::EaseInCubic: return "easeInCubic";
        case EasingPreset::EaseOutCubic: return "easeOutCubic";
        case EasingPreset::EaseInOutCubic: return "easeInOutCubic";
        case EasingPreset::EaseInOutSine: return "easeInOutSine";
    }
    return "easeOutCubic";
}

bool parseColor(const std::string& text, Rgba& out) {
    if (text.empty() || text[0] != '#' || (text.size() != 7 && text.size() != 9)) {
        return false;
    }
    auto hex = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    const bool hasAlpha = text.size() == 9;
    const std::size_t count = hasAlpha ? 4 : 3;
    unsigned char bytes[4] = {255, 0, 0, 0};
    for (std::size_t i = 0; i < count; ++i) {
        const std::size_t position = 1 + i * 2;
        const int high = hex(text[position]);
        const int low = hex(text[position + 1]);
        if (high < 0 || low < 0) {
            return false;
        }
        bytes[i] = static_cast<unsigned char>(high * 16 + low);
    }
    if (hasAlpha) {
        out.a = bytes[0];
        out.r = bytes[1];
        out.g = bytes[2];
        out.b = bytes[3];
    } else {
        out.a = 255;
        out.r = bytes[0];
        out.g = bytes[1];
        out.b = bytes[2];
    }
    return true;
}

/// 解析单个 step 节点；批量脚本与实时模式共用同一套取值规则。
bool parsePointPair(const gjson::Value& node, const char* key, PointD& out, std::string& error) {
    const gjson::Value* value = node.find(key);
    if (value == nullptr) {
        return true;
    }
    if (value->kind == gjson::Value::Kind::Array && value->items.size() == 2) {
        out.x = value->items[0].number;
        out.y = value->items[1].number;
        return true;
    }
    if (value->kind == gjson::Value::Kind::Object) {
        out.x = numberOr(*value, "x", out.x);
        out.y = numberOr(*value, "y", out.y);
        return true;
    }
    error = std::string(key) + " 必须是 [x, y] 或 {x, y}";
    return false;
}

bool parseTraceSpec(const gjson::Value& node, const Options& options, TraceSpec& spec,
                    std::string& error) {
    spec = TraceSpec{};
    const std::string type = stringOr(node, "type", "circle");
    if (type == "points") {
        spec.type = TraceSpec::Type::Points;
    } else if (type == "bezier") {
        spec.type = TraceSpec::Type::Bezier;
    } else if (type == "quadratic") {
        spec.type = TraceSpec::Type::Quadratic;
    } else if (type == "circle") {
        spec.type = TraceSpec::Type::Circle;
    } else if (type == "ellipse") {
        spec.type = TraceSpec::Type::Ellipse;
    } else if (type == "arc") {
        spec.type = TraceSpec::Type::Arc;
    } else if (type == "wave") {
        spec.type = TraceSpec::Type::Wave;
    } else if (type == "spiral") {
        spec.type = TraceSpec::Type::Spiral;
    } else if (type == "lissajous") {
        spec.type = TraceSpec::Type::Lissajous;
    } else if (type == "rose") {
        spec.type = TraceSpec::Type::Rose;
    } else if (type == "function") {
        spec.type = TraceSpec::Type::Function;
    } else if (type == "chain") {
        spec.type = TraceSpec::Type::Chain;
    } else {
        error = "未知轨迹类型：" + type;
        return false;
    }

    if (const gjson::Value* origin = node.find("origin")) {
        if (origin->kind == gjson::Value::Kind::String) {
            if (origin->text == "cursor") {
                spec.origin = TraceSpec::Origin::Cursor;
            } else if (origin->text == "screenCenter") {
                spec.origin = TraceSpec::Origin::ScreenCenter;
            } else if (origin->text == "primaryCenter") {
                spec.origin = TraceSpec::Origin::PrimaryCenter;
            } else if (origin->text == "point") {
                spec.origin = TraceSpec::Origin::Point;
            } else {
                error = "未知原点：" + origin->text;
                return false;
            }
        } else if (origin->kind == gjson::Value::Kind::Object) {
            spec.origin = TraceSpec::Origin::Point;
            spec.originX = numberOr(*origin, "x", 0.0);
            spec.originY = numberOr(*origin, "y", 0.0);
        } else {
            error = "origin 必须是字符串或 {x, y}";
            return false;
        }
    }
    if (const gjson::Value* offset = node.find("offset");
        offset != nullptr && offset->kind == gjson::Value::Kind::Array && offset->items.size() == 2) {
        spec.offsetX = offset->items[0].number;
        spec.offsetY = offset->items[1].number;
    }
    spec.originX = numberOr(node, "originX", spec.originX);
    spec.originY = numberOr(node, "originY", spec.originY);
    spec.offsetX = numberOr(node, "offsetX", spec.offsetX);
    spec.offsetY = numberOr(node, "offsetY", spec.offsetY);

    if (!intInRange(node, "segments", "trace.segments", 2, 4096, 256, spec.segments, error) ||
        !intInRange(node, "samples", "trace.samples", 2, 1000, 0, spec.samples, error) ||
        !intInRange(node, "repeat", "trace.repeat", 1, 1000, 1, spec.repeat, error)) {
        return false;
    }
    if (const gjson::Value* reverse = node.find("reverse")) {
        spec.reverse = reverse->boolean;
    }
    const std::string pace = stringOr(node, "pace", "time");
    if (pace == "arcLength" || pace == "arc-length") {
        spec.pace = TraceSpec::Pace::ArcLength;
    } else if (pace == "time") {
        spec.pace = TraceSpec::Pace::Time;
    } else {
        error = "未知 pace：" + pace + "（支持 time / arcLength）";
        return false;
    }
    spec.paceSet = node.find("pace") != nullptr;
    const std::string inject = stringOr(node, "inject", stringOr(node, "payload", "sampled"));
    if (inject == "sampled") {
        spec.inject = TraceSpec::Inject::Sampled;
    } else if (inject == "final") {
        spec.inject = TraceSpec::Inject::Final;
    } else if (inject == "none") {
        spec.inject = TraceSpec::Inject::None;
    } else {
        error = "未知 inject：" + inject + "（支持 sampled / final / none）";
        return false;
    }
    if (const gjson::Value* injectNode = node.find("inject");
        injectNode != nullptr && injectNode->kind == gjson::Value::Kind::Boolean) {
        spec.inject = injectNode->boolean ? TraceSpec::Inject::Sampled : TraceSpec::Inject::None;
    }
    if (const gjson::Value* payload = node.find("payload");
        payload != nullptr && payload->kind == gjson::Value::Kind::Boolean) {
        spec.inject = payload->boolean ? TraceSpec::Inject::Sampled : TraceSpec::Inject::None;
    }
    const std::string unit = stringOr(node, "angleUnit", "deg");
    if (unit == "rad" || unit == "radians") {
        spec.angleUnit = TraceSpec::AngleUnit::Radians;
    } else if (unit == "deg" || unit == "degrees") {
        spec.angleUnit = TraceSpec::AngleUnit::Degrees;
    } else {
        error = "未知 angleUnit：" + unit + "（支持 deg / rad）";
        return false;
    }
    if (const gjson::Value* easing = node.find("easing")) {
        Easing parsed;
        if (!parseEasing(*easing, parsed, error)) {
            return false;
        }
        spec.easing = parsed;
    }
    spec.window = stringOr(node, "window", "");
    if (const gjson::Value* approach = node.find("approach")) {
        if (approach->kind == gjson::Value::Kind::Number) {
            if (!numberInRange(*approach, "trace.approach", 0.0, kMaxStepDurationMs, spec.approachMs,
                               error)) {
                return false;
            }
            spec.approachAuto = false;
        } else if (approach->kind == gjson::Value::Kind::String) {
            if (approach->text == "auto") {
                spec.approachAuto = true;
            } else if (approach->text == "teleport") {
                spec.approachAuto = false;
                spec.approachMs = 0.0;
            } else {
                error = "未知 approach：" + approach->text + "（支持 auto / teleport / 毫秒数）";
                return false;
            }
        } else {
            error = "approach 必须是 \"auto\"、\"teleport\" 或毫秒数";
            return false;
        }
    }
    if (const gjson::Value* easing = node.find("approachEasing")) {
        Easing parsed;
        if (!parseEasing(*easing, parsed, error)) {
            return false;
        }
        spec.approachEasing = parsed;
    }

    switch (spec.type) {
    case TraceSpec::Type::Points: {
        const gjson::Value* points = node.find("points");
        if (points == nullptr || points->kind != gjson::Value::Kind::Array) {
            error = "points 轨迹需要 points 数组";
            return false;
        }
        for (const gjson::Value& item : points->items) {
            PointD point;
            if (item.kind == gjson::Value::Kind::Array && item.items.size() == 2) {
                point.x = item.items[0].number;
                point.y = item.items[1].number;
            } else if (item.kind == gjson::Value::Kind::Object) {
                point.x = numberOr(item, "x", 0.0);
                point.y = numberOr(item, "y", 0.0);
            } else {
                error = "points 的每个顶点必须是 [x, y] 或 {x, y}";
                return false;
            }
            spec.points.push_back(point);
        }
        if (const gjson::Value* closed = node.find("closed")) {
            spec.closed = closed->boolean;
        }
        const std::string smooth = stringOr(node, "smooth", "none");
        if (smooth == "catmull" || smooth == "catmullRom") {
            spec.smooth = TraceSpec::Smooth::Catmull;
        } else if (smooth == "none" || smooth == "linear") {
            spec.smooth = TraceSpec::Smooth::None;
        } else {
            error = "未知 smooth：" + smooth + "（支持 none / catmull）";
            return false;
        }
        spec.tension = std::clamp(numberOr(node, "tension", 0.5), 0.0, 1.0);
        break;
    }
    case TraceSpec::Type::Bezier: {
        if (!parsePointPair(node, "p0", spec.p0, error) ||
            !parsePointPair(node, "p1", spec.p1, error) ||
            !parsePointPair(node, "p2", spec.p2, error) ||
            !parsePointPair(node, "p3", spec.p3, error)) {
            return false;
        }
        break;
    }
    case TraceSpec::Type::Quadratic: {
        if (!parsePointPair(node, "p0", spec.p0, error) ||
            !parsePointPair(node, "p1", spec.p1, error) ||
            !parsePointPair(node, "p2", spec.p2, error)) {
            return false;
        }
        break;
    }
    case TraceSpec::Type::Circle: {
        spec.radius = numberOr(node, "radius", 100.0);
        spec.startAngle = numberOr(node, "startAngle", 0.0);
        if (const gjson::Value* clockwise = node.find("clockwise")) {
            spec.clockwise = clockwise->boolean;
        }
        break;
    }
    case TraceSpec::Type::Ellipse:
    case TraceSpec::Type::Arc: {
        // radius 是 rx = ry 的简写；与显式 rx/ry 同现时以显式值为准，并在 stderr 告警一次。
        if (const gjson::Value* radius = node.find("radius");
            radius != nullptr && radius->kind == gjson::Value::Kind::Number && radius->number > 0.0) {
            if (node.find("rx") != nullptr || node.find("ry") != nullptr) {
                std::fprintf(stderr, "警告：椭圆/圆弧同时设置了 radius 与 rx/ry，按显式 rx/ry 处理。\n");
            }
            spec.rx = radius->number;
            spec.ry = radius->number;
        }
        spec.rx = numberOr(node, "rx", spec.rx);
        spec.ry = numberOr(node, "ry", spec.ry);
        spec.rotation = numberOr(node, "rotation", 0.0);
        spec.startAngle = numberOr(node, "startAngle", 0.0);
        spec.sweep = numberOr(node, "sweep", spec.type == TraceSpec::Type::Arc ? 90.0 : 0.0);
        if (const gjson::Value* clockwise = node.find("clockwise")) {
            spec.clockwise = clockwise->boolean;
        }
        break;
    }
    case TraceSpec::Type::Wave: {
        spec.amplitude = numberOr(node, "amplitude", 40.0);
        spec.wavelength = numberOr(node, "wavelength", 120.0);
        spec.length = numberOr(node, "length", 240.0);
        spec.phase = numberOr(node, "phase", 0.0);
        spec.decay = numberOr(node, "decay", 0.0);
        const std::string axis = stringOr(node, "axis", "x");
        if (axis == "y") {
            spec.axis = TraceSpec::Axis::Y;
        } else if (axis == "x") {
            spec.axis = TraceSpec::Axis::X;
        } else {
            error = "未知 axis：" + axis;
            return false;
        }
        break;
    }
    case TraceSpec::Type::Spiral: {
        // spiralKind 是唯一规范字段；logarithmic 是历史拼写，规范化成 log。
        const std::string spiralKind = stringOr(node, "spiralKind", "archimedean");
        if (spiralKind == "archimedean") {
            spec.spiralKind = TraceSpec::SpiralKind::Archimedean;
        } else if (spiralKind == "log" || spiralKind == "logarithmic") {
            spec.spiralKind = TraceSpec::SpiralKind::Logarithmic;
        } else {
            error = "未知 spiralKind：" + spiralKind + "（支持 archimedean / log）";
            return false;
        }
        spec.turns = numberOr(node, "turns", 2.0);
        spec.startRadius = numberOr(node, "startRadius", 10.0);
        spec.endRadius = numberOr(node, "endRadius", 100.0);
        break;
    }
    case TraceSpec::Type::Lissajous: {
        spec.ampX = numberOr(node, "ampX", 100.0);
        spec.ampY = numberOr(node, "ampY", 100.0);
        spec.freqX = numberOr(node, "freqX", 3.0);
        spec.freqY = numberOr(node, "freqY", 2.0);
        spec.phase = numberOr(node, "phase", 0.0);
        break;
    }
    case TraceSpec::Type::Rose: {
        spec.radius = numberOr(node, "radius", 100.0);
        spec.k = numberOr(node, "k", 5.0);
        break;
    }
    case TraceSpec::Type::Function: {
        const std::string form = stringOr(node, "form", "");
        if (form == "yOfX" || form == "y") {
            spec.form = TraceSpec::Form::YOfX;
        } else if (form == "parametric" || form == "param") {
            spec.form = TraceSpec::Form::Parametric;
        } else if (form == "polar") {
            spec.form = TraceSpec::Form::Polar;
        } else {
            error = "function 需要 form：yOfX / parametric / polar";
            return false;
        }
        spec.expr = stringOr(node, "expr", "");
        spec.xExpr = stringOr(node, "xExpr", "");
        spec.yExpr = stringOr(node, "yExpr", "");
        spec.rExpr = stringOr(node, "rExpr", "");
        spec.xMin = numberOr(node, "xMin", 0.0);
        spec.xMax = numberOr(node, "xMax", 6.283185307179586);
        spec.tMin = numberOr(node, "tMin", 0.0);
        spec.tMax = numberOr(node, "tMax", 6.283185307179586);
        spec.thetaMin = numberOr(node, "thetaMin", 0.0);
        spec.thetaMax = numberOr(node, "thetaMax", 6.283185307179586);
        if (const gjson::Value* vars = node.find("vars")) {
            if (vars->kind == gjson::Value::Kind::Object) {
                for (const auto& member : vars->members) {
                    if (member.second.kind == gjson::Value::Kind::Number) {
                        spec.vars[member.first] = member.second.number;
                    }
                }
            }
        }
        spec.scaleX = numberOr(node, "scaleX", 1.0);
        spec.scaleY = numberOr(node, "scaleY", 1.0);
        if (const gjson::Value* fit = node.find("fit")) {
            spec.fit = fit->boolean;
        }
        spec.fitWidth = numberOr(node, "fitWidth", 480.0);
        spec.fitHeight = numberOr(node, "fitHeight", 320.0);
        spec.fitPadding = numberOr(node, "fitPadding", 8.0);
        const std::string onInvalid = stringOr(node, "onInvalid", "error");
        if (onInvalid == "skip") {
            spec.onInvalid = TraceSpec::InvalidPolicy::Skip;
        } else if (onInvalid == "error") {
            spec.onInvalid = TraceSpec::InvalidPolicy::Error;
        } else {
            error = "未知 onInvalid：" + onInvalid + "（支持 error / skip）";
            return false;
        }
        break;
    }
    case TraceSpec::Type::Chain: {
        const gjson::Value* parts = node.find("parts");
        if (parts == nullptr || parts->kind != gjson::Value::Kind::Array || parts->items.empty()) {
            error = "chain 需要非空的 parts 数组";
            return false;
        }
        for (const gjson::Value& item : parts->items) {
            TraceSpec part;
            if (!parseTraceSpec(item, options, part, error)) {
                return false;
            }
            if (item.find("duration") == nullptr) {
                error = "chain 的每个 part 都必须显式写 duration";
                return false;
            }
            if (part.type == TraceSpec::Type::Chain) {
                error = "chain 不能嵌套 chain";
                return false;
            }
            spec.parts.push_back(std::move(part));
        }
        if (node.find("duration") != nullptr) {
            error = "chain 的步骤级 duration 必须省略，时长由各 part 决定";
            return false;
        }
        break;
    }
    }

    if (const gjson::Value* duration = node.find("duration");
        duration != nullptr && duration->kind == gjson::Value::Kind::Number) {
        if (!numberInRange(*duration, "trace.duration", 1.0, kMaxStepDurationMs, spec.duration, error)) {
            return false;
        }
        spec.durationSet = true;
    } else if (spec.type != TraceSpec::Type::Chain) {
        spec.durationSet = true;
        spec.duration = options.defaultTraceMs;
    }
    if (const gjson::Value* anchor = node.find("anchor")) {
        if (anchor->kind == gjson::Value::Kind::String) {
            if (anchor->text == "previous") {
                spec.anchor = TraceSpec::Anchor::Previous;
            } else if (anchor->text == "origin") {
                spec.anchor = TraceSpec::Anchor::Origin;
            } else {
                error = "未知 anchor：" + anchor->text + "（支持 origin / previous）";
                return false;
            }
        }
    }
    return true;
}

bool parseStepValue(const gjson::Value& node, const Options& options, Step& step,
                    std::string& error) {
    const std::string action = stringOr(node, "action", "");

    step = Step{};
    step.label = stringOr(node, "label", "");
    step.duration = options.defaultMoveMs;
    step.dragDuration = options.defaultDragMs;
    // trace 步骤的 duration 属于轨迹参数（下层有 1ms 下界与自己的字段名），
    // 由 parseTraceSpec 校验，避免同一字段被这里先用 "duration" 的名字抢先拒绝，
    // 报出与用户书写位置对不上的错误。
    if (action != "trace") {
        if (const gjson::Value* duration = node.find("duration");
            duration != nullptr && duration->kind == gjson::Value::Kind::Number) {
            double value = 0.0;
            if (!numberInRange(*duration, "duration", 0.0, kMaxStepDurationMs, value, error)) {
                return false;
            }
            step.duration = value;
            step.dragDuration = value;
        }
    }

    if (action == "move") {
        step.kind = Step::Kind::Move;
        if (!intInRange(node, "x", "move.x", -kCoordinateLimit, kCoordinateLimit, 0, step.x, error) ||
            !intInRange(node, "y", "move.y", -kCoordinateLimit, kCoordinateLimit, 0, step.y, error)) {
            return false;
        }
        if (const gjson::Value* easing = node.find("easing")) {
            Easing parsed;
            if (!parseEasing(*easing, parsed, error)) {
                return false;
            }
            step.easing = parsed;
        }
    } else if (action == "click") {
        step.kind = Step::Kind::Click;
        const std::string button = stringOr(node, "button", "left");
        step.button = button == "right"   ? MouseButton::Right
                      : button == "middle" ? MouseButton::Middle
                                           : MouseButton::Left;
        if (!intInRange(node, "count", "click.count", 1, 3, 1, step.count, error)) {
            return false;
        }
        if (const gjson::Value* hold = node.find("holdMs");
            hold != nullptr && hold->kind == gjson::Value::Kind::Number) {
            double value = 0.0;
            if (!numberInRange(*hold, "click.holdMs", 10.0, 2000.0, value, error)) {
                return false;
            }
            step.holdMs = value;
        }
        if (const gjson::Value* target = node.find("target")) {
            TargetSelector selector;
            if (!parseTarget(*target, selector, error)) {
                return false;
            }
            step.target = selector;
        }
    } else if (action == "down") {
        step.kind = Step::Kind::Down;
        const std::string button = stringOr(node, "button", "left");
        step.button = button == "right"   ? MouseButton::Right
                      : button == "middle" ? MouseButton::Middle
                                           : MouseButton::Left;
    } else if (action == "up") {
        step.kind = Step::Kind::Up;
        const std::string button = stringOr(node, "button", "left");
        step.button = button == "right"   ? MouseButton::Right
                      : button == "middle" ? MouseButton::Middle
                                           : MouseButton::Left;
    } else if (action == "drag") {
        step.kind = Step::Kind::Drag;
        if (const gjson::Value* from = node.find("from")) {
            PointI parsed;
            if (!pointInRange(*from, "drag.from", parsed, error)) {
                return false;
            }
            step.from = parsed;
        }
        if (const gjson::Value* to = node.find("to")) {
            PointI parsed;
            if (!pointInRange(*to, "drag.to", parsed, error)) {
                return false;
            }
            step.to = parsed;
        }
        const std::string button = stringOr(node, "button", "left");
        step.button = button == "right"   ? MouseButton::Right
                      : button == "middle" ? MouseButton::Middle
                                           : MouseButton::Left;
        if (const gjson::Value* easing = node.find("easing")) {
            Easing parsed;
            if (!parseEasing(*easing, parsed, error)) {
                return false;
            }
            step.easing = parsed;
        }
    } else if (action == "scroll") {
        step.kind = Step::Kind::Scroll;
        if (const gjson::Value* dx = node.find("dx");
            dx != nullptr && dx->kind == gjson::Value::Kind::Number) {
            int value = 0;
            if (!intInRange(node, "dx", "scroll.dx", -kScrollWheelLimit, kScrollWheelLimit, 0, value, error)) {
                return false;
            }
            step.dx = value;
        }
        if (const gjson::Value* dy = node.find("dy");
            dy != nullptr && dy->kind == gjson::Value::Kind::Number) {
            int value = 0;
            if (!intInRange(node, "dy", "scroll.dy", -kScrollWheelLimit, kScrollWheelLimit, 0, value, error)) {
                return false;
            }
            step.dy = value;
        }
        if (const gjson::Value* target = node.find("target")) {
            TargetSelector selector;
            if (!parseTarget(*target, selector, error)) {
                return false;
            }
            step.target = selector;
        }
    } else if (action == "keyDown" || action == "keyUp" || action == "keyPress") {
        step.kind = action == "keyDown" ? Step::Kind::KeyDown :
                    action == "keyUp" ? Step::Kind::KeyUp : Step::Kind::KeyPress;
        if (!parseKey(stringOr(node, "key", ""), step.key)) {
            error = "未知按键：" + stringOr(node, "key", "");
            return false;
        }
        if (const gjson::Value* hold = node.find("holdMs")) {
            double value = 0.0;
            if (!numberInRange(*hold, "key.holdMs", 10.0, kMaxStepDurationMs, value, error)) {
                return false;
            }
            step.holdMs = value;
        }
    } else if (action == "trace") {
        step.kind = Step::Kind::Trace;
        if (!parseTraceSpec(node, options, step.trace, error)) {
            return false;
        }
        step.duration = step.trace.duration;
    } else if (action == "wait") {
        step.kind = Step::Kind::Wait;
        step.ms = options.defaultWaitMs;
        if (const gjson::Value* ms = node.find("ms");
            ms != nullptr && ms->kind == gjson::Value::Kind::Number) {
            if (!numberInRange(*ms, "wait.ms", 0.0, kMaxWaitMs, step.ms, error)) {
                return false;
            }
        }
    } else {
        error = "未知动作：" + action;
        return false;
    }
    return true;
}

bool parseScript(const gjson::Value& document, Script& script, std::string& error) {
    script = Script{};
    if (!intInRange(document, "version", "version", 1, 1, 1, script.version, error)) {
        return false;
    }
    script.name = stringOr(document, "name", "");
    script.description = stringOr(document, "description", "");

    gjson::Value configuredOptions;
    configuredOptions.kind = gjson::Value::Kind::Object;
    gjson::Value defaultsDocument;
    if (!loadConfiguredDefaults(defaultsDocument, error)) {
        return false;
    }
    if (const auto* defaults = defaultsDocument.find("options")) {
        configuredOptions = *defaults;
    }
    if (const gjson::Value* explicitOptions = document.find("options")) {
        configuredOptions = mergeOptions(configuredOptions, *explicitOptions);
    }
    const gjson::Value* options = configuredOptions.members.empty() ? document.find("options") : &configuredOptions;
    if (options) {
        Options& out = script.options;
        if (const auto* animation=options->find("animations")) {
            out.animations.enabled=booleanOr(*animation,"enabled",true);
            if (!numberInRange(*animation, "fadeMs", "options.animations.fadeMs", 0.0, 2000.0,
                               out.animations.fadeMs, out.animations.fadeMs, error) ||
                !numberInRange(*animation, "teleportMs", "options.animations.teleportMs", 0.0, 2000.0,
                               out.animations.teleportMs, out.animations.teleportMs, error)) {
                return false;
            }
        }
        if (const auto* swarm=options->find("swarm")) {
            out.swarm.enabled=booleanOr(*swarm,"enabled",false);
            if (!intInRange(*swarm, "concurrency", "options.swarm.concurrency", 1, 32, 12,
                            out.swarm.concurrency, error) ||
                !numberInRange(*swarm, "travelMs", "options.swarm.travelMs", 1.0, 10000.0, 600.0,
                               out.swarm.travelMs, error)) {
                return false;
            }
            if (const auto* seed = swarm->find("seed");
                seed != nullptr && seed->kind == gjson::Value::Kind::Number) {
                double value = 0.0;
                if (!numberInRange(*seed, "options.swarm.seed", 0.0, kMaxColorSeed, value, error)) {
                    return false;
                }
                out.swarm.seed = static_cast<unsigned>(value);
            }
        }
        if (const auto* notice=options->find("automationNotice")) {
            out.automationNotice.enabled=booleanOr(*notice,"enabled",true);
            out.automationNotice.text=stringOr(*notice,"text","自动化操作中");
            parseColor(stringOr(*notice,"color","#2D9CDB"),out.automationNotice.color);
            out.automationNotice.opacity=std::clamp(numberOr(*notice,"opacity",0.62),0.0,1.0);
            out.automationNotice.topHeight=static_cast<int>(std::clamp(numberOr(*notice,"topHeight",48),24.0,160.0));
            out.automationNotice.fontSize=static_cast<int>(std::clamp(numberOr(*notice,"fontSize",18),8.0,72.0));
            out.automationNotice.width=static_cast<int>(std::clamp(numberOr(*notice,"width",24),1.0,128.0));
        }
        if (const auto* automatic = options->find("autoMouse")) {
            out.autoMouse.enabled = booleanOr(*automatic,"enabled",false);
            if (const auto* point = automatic->find("spawn")) {
                PointI parsed;
                if (!pointInRange(*point, "options.autoMouse.spawn", parsed, error)) {
                    return false;
                }
                out.autoMouse.spawn = parsed;
            }
            if (!intInRange(*automatic, "maxCount", "options.autoMouse.maxCount", 1, 16, 8,
                            out.autoMouse.maxCount, error)) {
                return false;
            }
            out.autoMouse.replaceOldest = stringOr(*automatic,"overflow","replaceOldest")=="replaceOldest";
        }
        out.speed = std::clamp(numberOr(*options, "speed", 1.0), 0.1, 10.0);
        const std::string backend = stringOr(*options, "backend", "auto");
        if (backend == "wm") out.backend = BackendKind::Wm;
        else if (backend == "uia") out.backend = BackendKind::Uia;
        else if (backend == "cdp") out.backend = BackendKind::Cdp;
        else if (backend == "physical") out.backend = BackendKind::Physical;
        else out.backend = BackendKind::Auto;

        if (const gjson::Value* easing = options->find("easing")) {
            if (!parseEasing(*easing, out.easing, error)) {
                return false;
            }
        }
        out.trail = booleanOr(*options, "trail", true);
        out.trailMs = std::clamp(numberOr(*options, "trailMs", 260.0), 0.0, 5000.0);
        out.rippleMs = std::clamp(numberOr(*options, "rippleMs", 320.0), 0.0, 5000.0);
        out.scale = std::clamp(numberOr(*options, "scale", 1.0), 0.5, 3.0);
        out.opacity = std::clamp(numberOr(*options, "opacity", 0.95), 0.0, 1.0);

        if (const gjson::Value* cursor = options->find("cursor")) {
            // classic 与 mouse01 现在都指向 Mouse01 造型（保留旧名字以兼容脚本）。
            out.cursor.shape = CursorShape::Mouse01;
            parseColor(stringOr(*cursor, "primary", "#4FD6FF"), out.cursor.primary);
            parseColor(stringOr(*cursor, "secondary", "#0A6EC4"), out.cursor.secondary);
            parseColor(stringOr(*cursor, "outline", "#FFFFFF"), out.cursor.outline);
            out.cursor.outlineWidth =
                std::clamp(numberOr(*cursor, "outlineWidth", 1.4), 0.0, 5.0);
            parseColor(stringOr(*cursor, "trail", "#FFFFFF"), out.cursor.trail);
            out.cursor.trailOpacity = std::clamp(numberOr(*cursor, "trailOpacity", 0.43), 0.0, 1.0);
            out.cursor.trailWidth = std::clamp(numberOr(*cursor, "trailWidth", 4.5), 0.1, 12.0);
            if (const gjson::Value* halo = cursor->find("halo")) {
                if (halo->kind == gjson::Value::Kind::Boolean) {
                    out.cursor.halo.enabled = halo->boolean;
                } else if (halo->kind == gjson::Value::Kind::Object) {
                    out.cursor.halo.enabled = booleanOr(*halo, "enabled", out.cursor.halo.enabled);
                    out.cursor.halo.radius =
                        std::clamp(numberOr(*halo, "radius", out.cursor.halo.radius), 0.0, 200.0);
                    out.cursor.halo.opacity =
                        std::clamp(numberOr(*halo, "opacity", out.cursor.halo.opacity), 0.0, 1.0);
                }
            }
        }
        if (const auto* colorSeed = options->find("colorSeed");
            colorSeed != nullptr && colorSeed->kind == gjson::Value::Kind::Number) {
            double value = 0.0;
            if (!numberInRange(*colorSeed, "options.colorSeed", 0.0, kMaxColorSeed, value, error)) {
                return false;
            }
            out.colorSeed = static_cast<std::uint32_t>(value);
        }

        const std::string activity = stringOr(*options, "userActivity", "ignore");
        if (activity == "pause") out.userActivity = UserActivityPolicy::Pause;
        else if (activity == "cancel") out.userActivity = UserActivityPolicy::Cancel;
        else out.userActivity = UserActivityPolicy::Ignore;

        out.avoidUserCursor = booleanOr(*options, "avoidUserCursor", false);
        if (!intInRange(*options, "conflictRadius", "options.conflictRadius", 8, 500, 64,
                        out.conflictRadius, error) ||
            !intInRange(*options, "conflictTimeoutMs", "options.conflictTimeoutMs", 100, 60000, 5000,
                        out.conflictTimeoutMs, error)) {
            return false;
        }
        out.stopOnError = booleanOr(*options, "stopOnError", true);
        out.keyboardWindow = stringOr(*options, "keyboardWindow", "");
        out.showKeys = booleanOr(*options, "showKeys", true);
        if (const auto* keyOverlay = options->find("keyOverlay")) {
            out.keyOverlay.fontSize = static_cast<int>(std::clamp(numberOr(*keyOverlay, "fontSize", 52), 12.0, 128.0));
            out.keyOverlay.backgroundOpacity = std::clamp(numberOr(*keyOverlay, "backgroundOpacity", 0.73), 0.0, 1.0);
        }
        out.clickHoldMs = 60.0;
        if (!numberInRange(*options, "clickHoldMs", "options.clickHoldMs", 10.0, 2000.0, out.clickHoldMs,
                           out.clickHoldMs, error)) {
            return false;
        }
        out.defaultMoveMs = std::clamp(numberOr(*options, "defaultMoveMs", 400.0), 0.0, 60000.0);
        out.defaultWaitMs = std::clamp(numberOr(*options, "defaultWaitMs", 250.0), 0.0, 60000.0);
        out.defaultDragMs = std::clamp(numberOr(*options, "defaultDragMs", 600.0), 0.0, 60000.0);
        out.defaultTraceMs = std::clamp(numberOr(*options, "defaultTraceMs", 1600.0), 1.0, 60000.0);
        out.doubleClickIntervalMs = 500.0;
        if (!numberInRange(*options, "doubleClickIntervalMs", "options.doubleClickIntervalMs", 50.0, 2000.0,
                           out.doubleClickIntervalMs, out.doubleClickIntervalMs, error)) {
            return false;
        }
        if (!intInRange(*options, "cdpPort", "options.cdpPort", 1, 65535, 9222, out.cdpPort, error)) {
            return false;
        }
        const std::string cdpUrl = stringOr(*options, "cdpUrl", "");
        if (!cdpUrl.empty()) {
            out.cdpUrl = cdpUrl;
        }
    }

    const auto* tasks=document.find("tasks");
    const auto* nodes=tasks ? tasks : document.find("mice");
    if (nodes) {
        auto& children=tasks ? script.tasks : script.mice;
        const std::uint32_t colorSeed = script.options.colorSeed.value_or(
            static_cast<std::uint32_t>(std::random_device{}()));
        for (const auto& node : nodes->items) {
            gjson::Value child;
            child.kind = gjson::Value::Kind::Object;
            gjson::Value childOptions;
            childOptions.kind = gjson::Value::Kind::Object;
            if (!configuredOptions.members.empty()) childOptions = configuredOptions;
            if (const auto* overrides = node.find("options")) childOptions = mergeOptions(childOptions, *overrides);
            child.members.emplace_back("options", childOptions);
            child.members.emplace_back("steps", *node.find("steps"));
            Script track;
            if (!parseScript(child, track, error)) return false;
            track.options.swarm.enabled=false; // 根调度设置不构成任务内的第二层蜂群。
            track.id = stringOr(node, "id", "");
            track.name = track.id;
            if (const auto* start = node.find("start")) {
                PointI parsed;
                if (!pointInRange(*start, tasks ? "tasks.start" : "mice.start", parsed, error)) {
                    return false;
                }
                track.start = parsed;
            }
            if (const auto* at = node.find("at")) {
                PointI parsed;
                if (!pointInRange(*at, "tasks.at", parsed, error)) {
                    return false;
                }
                track.start = parsed;
            }
            // 默认按轨分色；显式给出 primary 时尊重用户设置。
            const auto* appearance = childOptions.find("cursor");
            if (!appearance || !appearance->find("primary")) {
                track.options.cursor.primary = generatedColor(colorSeed, static_cast<std::uint32_t>(children.size() + 1));
                track.options.cursor.secondary = track.options.cursor.primary;
            }
            children.push_back(std::move(track));
        }
        return true;
    }
    const gjson::Value* steps = document.find("steps");
    if (steps == nullptr || steps->kind != gjson::Value::Kind::Array) {
        error = "脚本缺少 steps 数组";
        return false;
    }

    for (std::size_t index = 0; index < steps->items.size(); ++index) {
        Step step;
        if (!parseStepValue(steps->items[index], script.options, step, error)) {
            return false;
        }
        script.steps.push_back(step);
    }

    return true;
}

double estimateDurationMs(const Script& script) {
    if (!script.tasks.empty()) {
        std::vector<double> lanes(static_cast<std::size_t>(std::max(1,script.options.swarm.concurrency)),0);
        for (const auto& task : script.tasks) {
            auto earliest=std::min_element(lanes.begin(),lanes.end());
            *earliest+=estimateDurationMs(task)+2*script.options.swarm.travelMs/std::max(task.options.speed,0.1);
        }
        return *std::max_element(lanes.begin(),lanes.end());
    }
    if (!script.mice.empty()) {
        double maximum = 0.0;
        for (const auto& mouse : script.mice) maximum = std::max(maximum, estimateDurationMs(mouse));
        return maximum;
    }
    double total = 0.0;
    for (const Step& step : script.steps) {
        switch (step.kind) {
            case Step::Kind::Move: total += step.duration; break;
            case Step::Kind::Click: {
                const double hold = step.holdMs.value_or(script.options.clickHoldMs);
                const int count = std::max(1, step.count);
                total += count * hold + (count - 1) * script.options.doubleClickIntervalMs;
                break;
            }
            case Step::Kind::Drag: total += step.dragDuration; break;
            case Step::Kind::KeyPress: total += step.holdMs.value_or(script.options.clickHoldMs); break;
            case Step::Kind::KeyDown:
            case Step::Kind::KeyUp: break;
            case Step::Kind::Wait: total += step.ms; break;
            case Step::Kind::Scroll: total += 100.0; break;
            case Step::Kind::Trace: {
                double loopMs = step.trace.duration;
                if (step.trace.type == TraceSpec::Type::Chain) {
                    loopMs = 0.0;
                    for (const TraceSpec& part : step.trace.parts) {
                        loopMs += part.duration;
                    }
                }
                total += loopMs * std::max(1, step.trace.repeat);
                if (!step.trace.approachAuto && step.trace.approachMs > 0.0) {
                    total += step.trace.approachMs;
                } else if (step.trace.approachAuto) {
                    total += 250.0;
                }
                break;
            }
            case Step::Kind::Down:
            case Step::Kind::Up: break;
        }
    }
    return total / std::max(script.options.speed, 0.1);
}

BackendKind chooseBackend(const Script& script) {
    if (script.options.backend != BackendKind::Auto) {
        return script.options.backend;
    }
    for (const Step& step : script.steps) {
        if (!step.target.has_value()) {
            continue;
        }
        return step.target->isWeb() ? BackendKind::Cdp : BackendKind::Uia;
    }
    return BackendKind::Wm;
}

std::vector<SchemaIssue> checkSemantics(const Script& script) {
    // 出现点可由根继承；合并后再检查，允许子轨单独关闭功能。
    std::vector<SchemaIssue> issues;
    const bool swarm=!script.tasks.empty();
    if (script.options.swarm.enabled!=swarm)
        issues.push_back({true,"$.options.swarm.enabled","蜂群模式必须启用 swarm.enabled 并使用 tasks"});
    if (swarm && script.options.autoMouse.enabled)
        issues.push_back({true,"$.options.autoMouse","蜂群模式与自动鼠标组不能同时启用"});

    if (!script.mice.empty() || swarm) {
        const auto& children=swarm ? script.tasks : script.mice;
        const std::string collection=swarm ? "$.tasks" : "$.mice";
        std::map<std::string, std::size_t> ids;
        std::size_t totalSteps = 0;
        for (std::size_t i = 0; i < children.size(); ++i) {
            const auto& mouse = children[i];
            const std::string path = collection+"[" + std::to_string(i) + "]";
            if (swarm && mouse.options.autoMouse.enabled)
                issues.push_back({true,path+".options.autoMouse","蜂群任务不能启用自动鼠标组"});
            if (!ids.emplace(mouse.id, i).second) issues.push_back({true, path + ".id", "鼠标 id 重复：" + mouse.id});
            for (auto issue : checkSemantics(mouse)) {
                issue.path = path + issue.path.substr(1);
                issues.push_back(std::move(issue));
            }
            totalSteps += mouse.steps.size();
        }
        if (totalSteps > 10000) issues.push_back({true, collection, "总步骤数超过 10000"});
        if (swarm && estimateDurationMs(script)>600000)
            issues.push_back({true,"$.tasks","蜂群名义排程超过10分钟上限"});
        return issues;
    }

    if (script.options.autoMouse.enabled && !script.options.autoMouse.spawn)
        issues.push_back({true,"$.options.autoMouse.spawn","启用自动多鼠标时必须定义出现点"});
    std::map<std::string, std::size_t> keys;
    for (std::size_t i = 0; i < script.steps.size(); ++i) {
        const Step& step = script.steps[i];
        const std::string path = "$.steps[" + std::to_string(i) + "]";
        if (step.kind == Step::Kind::KeyDown || step.kind == Step::Kind::KeyPress) {
            if (keys.count(step.key.code))
                issues.push_back({true, path, "按键 " + step.key.code + " 已按下"});
            if (step.kind == Step::Kind::KeyDown) keys.emplace(step.key.code, i);
        } else if (step.kind == Step::Kind::KeyUp && !keys.erase(step.key.code)) {
            issues.push_back({true, path, "keyUp 之前没有对应的 keyDown：" + step.key.code});
        }
    }
    for (const auto& [code, index] : keys)
        issues.push_back({true, "$.steps[" + std::to_string(index) + "]", "keyDown 没有对应的 keyUp：" + code});
    if (chooseBackend(script) == BackendKind::Cdp && !script.options.keyboardWindow.empty())
        issues.push_back({true, "$.options.keyboardWindow", "cdp 使用页面焦点，不支持 Windows 窗口标题"});
    if (chooseBackend(script) == BackendKind::Cdp) {
        for (std::size_t i = 0; i < script.steps.size(); ++i) {
            if (script.steps[i].kind == Step::Kind::Trace) {
                issues.push_back({true, "$.steps[" + std::to_string(i) + "]",
                                  "cdp 后端不支持坐标轨迹；请使用 wm 或 uia 后端"});
            }
        }
    }

    // down/up 配对：未闭合的按下状态会把目标应用一直卡在“按住”。
    struct Open {
        MouseButton button;
        int index;
    };
    std::vector<Open> open;
    for (std::size_t i = 0; i < script.steps.size(); ++i) {
        const Step& step = script.steps[i];
        if (step.kind == Step::Kind::Down) {
            if (std::any_of(open.begin(),open.end(),[&](const Open& entry){return entry.button==step.button;})) {
                issues.push_back({true,"$.steps["+std::to_string(i)+"]","鼠标按钮重复按下"});
                continue;
            }
            open.push_back(Open{step.button, static_cast<int>(i)});
        } else if (step.kind == Step::Kind::Up) {
            auto found = std::find_if(open.begin(), open.end(),
                                      [&](const Open& entry) { return entry.button == step.button; });
            if (found == open.end()) {
                issues.push_back(SchemaIssue{
                    true, "$.steps[" + std::to_string(i) + "]",
                    std::string("up(") + buttonName(step.button) + ") 之前没有对应的 down"});
            } else {
                open.erase(found);
            }
        }
    }
    for (const Open& entry : open) {
        issues.push_back(SchemaIssue{
            true, "$.steps[" + std::to_string(entry.index) + "]",
            std::string("down(") + buttonName(entry.button) + ") 没有对应的 up"});
    }

    if (estimateDurationMs(script) > 600000.0) {
        issues.push_back(SchemaIssue{true, "$", "脚本总时长超过 10 分钟上限"});
    }

    const BackendKind backend = chooseBackend(script);
    for (std::size_t i = 0; i < script.steps.size(); ++i) {
        const Step& step = script.steps[i];
        if (!step.target.has_value()) {
            continue;
        }
        const std::string path = "$.steps[" + std::to_string(i) + "].target";
        const TargetSelector& target = *step.target;
        if (target.isWeb()) {
            if (backend == BackendKind::Wm || backend == BackendKind::Uia) {
                issues.push_back(SchemaIssue{
                    true, path, "selector 目标需要 cdp 后端；请把 options.backend 设为 \"cdp\""});
            }
            if (!target.window.empty()) {
                issues.push_back(SchemaIssue{false, path,
                                             "window 过滤只对 uia 目标生效，selector 会忽略"});
            }
        } else {
            if (backend == BackendKind::Wm) {
                issues.push_back(SchemaIssue{
                    true, path, "automationId/name 目标需要 uia 后端；请把 options.backend 设为 \"uia\""});
            } else if (backend == BackendKind::Cdp) {
                issues.push_back(SchemaIssue{
                    true, path, "automationId/name 目标需要 uia 后端，cdp 只支持 selector"});
            }
        }
    }

    if (script.options.backend == BackendKind::Physical) {
        issues.push_back(SchemaIssue{false, "$.options.backend",
                                     "physical 后端会移动真实光标，运行时需要 --allow-physical"});
    }
    if (script.options.avoidUserCursor &&
        script.options.userActivity == UserActivityPolicy::Pause) {
        issues.push_back(SchemaIssue{
            false, "$.options.avoidUserCursor",
            "avoidUserCursor 与 userActivity=pause 叠加可能让脚本长时间停在原地"});
    }

    return issues;
}

std::string traceTypeName(const TraceSpec& trace) {
    switch (trace.type) {
    case TraceSpec::Type::Points: return "顶点路径";
    case TraceSpec::Type::Bezier: return "贝塞尔";
    case TraceSpec::Type::Quadratic: return "二次贝塞尔";
    case TraceSpec::Type::Circle: return "圆";
    case TraceSpec::Type::Ellipse: return "椭圆";
    case TraceSpec::Type::Arc: return "圆弧";
    case TraceSpec::Type::Wave: return "波浪";
    case TraceSpec::Type::Spiral: return "螺线";
    case TraceSpec::Type::Lissajous: return "李萨如";
    case TraceSpec::Type::Rose: return "玫瑰线";
    case TraceSpec::Type::Function: return "函数";
    case TraceSpec::Type::Chain: return "链式";
    }
    return "轨迹";
}

std::string describeStep(const Step& step, const Options& options) {
    char buffer[256];
    switch (step.kind) {
        case Step::Kind::KeyDown:
        case Step::Kind::KeyUp:
        case Step::Kind::KeyPress:
            return std::string(step.kind == Step::Kind::KeyDown ? "按下键 " :
                               step.kind == Step::Kind::KeyUp ? "抬起键 " : "敲击键 ") +
                   step.key.code + (step.label.empty() ? "" : "（" + step.label + "）");
        case Step::Kind::Move:
            std::snprintf(buffer, sizeof(buffer), "移动 (%d, %d) %.0fms", step.x, step.y,
                          step.duration / std::max(options.speed, 0.1));
            break;
        case Step::Kind::Click:
            std::snprintf(buffer, sizeof(buffer), "点击 %s x%d", buttonName(step.button),
                          step.count);
            break;
        case Step::Kind::Down:
            std::snprintf(buffer, sizeof(buffer), "按下 %s", buttonName(step.button));
            break;
        case Step::Kind::Up:
            std::snprintf(buffer, sizeof(buffer), "抬起 %s", buttonName(step.button));
            break;
        case Step::Kind::Drag:
            std::snprintf(buffer, sizeof(buffer), "拖拽到 (%d, %d) %.0fms", step.to.x, step.to.y,
                          step.dragDuration / std::max(options.speed, 0.1));
            break;
        case Step::Kind::Scroll:
            std::snprintf(buffer, sizeof(buffer), "滚动 dx=%d dy=%d", step.dx.value_or(0),
                          step.dy.value_or(0));
            break;
        case Step::Kind::Wait:
            std::snprintf(buffer, sizeof(buffer), "等待 %.0fms",
                          step.ms / std::max(options.speed, 0.1));
            break;
        case Step::Kind::Trace: {
            double loopMs = step.trace.duration;
            if (step.trace.type == TraceSpec::Type::Chain) {
                loopMs = 0.0;
                for (const TraceSpec& part : step.trace.parts) {
                    loopMs += part.duration;
                }
            }
            std::snprintf(buffer, sizeof(buffer), "轨迹 %s %.0fms x%d", traceTypeName(step.trace).c_str(),
                          loopMs * std::max(1, step.trace.repeat) / std::max(options.speed, 0.1),
                          step.trace.repeat);
            break;
        }
    }
    std::string text = buffer;
    if (!step.label.empty()) {
        text += "（" + step.label + "）";
    }
    return text;
}
