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

bool parseScript(const gjson::Value& document, Script& script, std::string& error) {
    script = Script{};
    script.version = static_cast<int>(numberOr(document, "version", 1));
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
            out.animations.fadeMs=numberOr(*animation,"fadeMs",180);
            out.animations.teleportMs=numberOr(*animation,"teleportMs",240);
        }
        if (const auto* swarm=options->find("swarm")) {
            out.swarm.enabled=booleanOr(*swarm,"enabled",false);
            out.swarm.concurrency=static_cast<int>(numberOr(*swarm,"concurrency",12));
            out.swarm.travelMs=numberOr(*swarm,"travelMs",600);
            if (const auto* seed=swarm->find("seed")) out.swarm.seed=static_cast<unsigned>(seed->number);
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
            if (const auto* point = automatic->find("spawn"))
                out.autoMouse.spawn = PointI{static_cast<int>(point->items[0].number),static_cast<int>(point->items[1].number)};
            out.autoMouse.maxCount = static_cast<int>(numberOr(*automatic,"maxCount",8));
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
        }
        if (const auto* colorSeed = options->find("colorSeed");
            colorSeed != nullptr && colorSeed->kind == gjson::Value::Kind::Number) {
            out.colorSeed = static_cast<std::uint32_t>(colorSeed->number);
        }

        const std::string activity = stringOr(*options, "userActivity", "ignore");
        if (activity == "pause") out.userActivity = UserActivityPolicy::Pause;
        else if (activity == "cancel") out.userActivity = UserActivityPolicy::Cancel;
        else out.userActivity = UserActivityPolicy::Ignore;

        out.avoidUserCursor = booleanOr(*options, "avoidUserCursor", false);
        out.conflictRadius = static_cast<int>(numberOr(*options, "conflictRadius", 64));
        out.conflictTimeoutMs = static_cast<int>(numberOr(*options, "conflictTimeoutMs", 5000));
        out.stopOnError = booleanOr(*options, "stopOnError", true);
        out.keyboardWindow = stringOr(*options, "keyboardWindow", "");
        out.showKeys = booleanOr(*options, "showKeys", true);
        if (const auto* keyOverlay = options->find("keyOverlay")) {
            out.keyOverlay.fontSize = static_cast<int>(std::clamp(numberOr(*keyOverlay, "fontSize", 52), 12.0, 128.0));
            out.keyOverlay.backgroundOpacity = std::clamp(numberOr(*keyOverlay, "backgroundOpacity", 0.73), 0.0, 1.0);
        }
        out.clickHoldMs = numberOr(*options, "clickHoldMs", 60.0);
        out.defaultMoveMs = std::clamp(numberOr(*options, "defaultMoveMs", 400.0), 0.0, 60000.0);
        out.defaultWaitMs = std::clamp(numberOr(*options, "defaultWaitMs", 250.0), 0.0, 60000.0);
        out.defaultDragMs = std::clamp(numberOr(*options, "defaultDragMs", 600.0), 0.0, 60000.0);
        out.doubleClickIntervalMs = numberOr(*options, "doubleClickIntervalMs", 500.0);
        out.cdpPort = static_cast<int>(numberOr(*options, "cdpPort", 9222));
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
            if (const auto* start = node.find("start")) track.start = PointI{
                static_cast<int>(start->items[0].number), static_cast<int>(start->items[1].number)};
            if (const auto* at=node.find("at")) track.start=PointI{
                static_cast<int>(at->items[0].number),static_cast<int>(at->items[1].number)};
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
        const gjson::Value& node = steps->items[index];
        const std::string action = stringOr(node, "action", "");
        Step step;
        step.label = stringOr(node, "label", "");
        step.duration = numberOr(node, "duration", script.options.defaultMoveMs);
        step.dragDuration = numberOr(node, "duration", script.options.defaultDragMs);

        if (action == "move") {
            step.kind = Step::Kind::Move;
            step.x = static_cast<int>(numberOr(node, "x", 0));
            step.y = static_cast<int>(numberOr(node, "y", 0));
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
            step.count = std::clamp(static_cast<int>(numberOr(node, "count", 1)), 1, 3);
            if (const gjson::Value* hold = node.find("holdMs");
                hold != nullptr && hold->kind == gjson::Value::Kind::Number) {
                step.holdMs = hold->number;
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
                if (from->kind == gjson::Value::Kind::Array && from->items.size() == 2) {
                    step.from = PointI{static_cast<int>(from->items[0].number),
                                       static_cast<int>(from->items[1].number)};
                }
            }
            const gjson::Value* to = node.find("to");
            if (to != nullptr && to->kind == gjson::Value::Kind::Array && to->items.size() == 2) {
                step.to = PointI{static_cast<int>(to->items[0].number),
                                 static_cast<int>(to->items[1].number)};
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
                step.dx = static_cast<int>(dx->number);
            }
            if (const gjson::Value* dy = node.find("dy");
                dy != nullptr && dy->kind == gjson::Value::Kind::Number) {
                step.dy = static_cast<int>(dy->number);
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
            if (const auto* hold = node.find("holdMs")) step.holdMs = hold->number;
        } else if (action == "wait") {
            step.kind = Step::Kind::Wait;
            step.ms = numberOr(node, "ms", script.options.defaultWaitMs);
        } else {
            error = "未知动作：" + action;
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
    }
    std::string text = buffer;
    if (!step.label.empty()) {
        text += "（" + step.label + "）";
    }
    return text;
}
