// 数值边界回归（P1-9）：坐标、时长、采样参数越界必须在 Schema 与解析层都被拒绝。
// 背景：Schema 的 integer 只校验 floor(n)==n，1e10 这类数值能通过类型校验，
// 再在 static_cast<int> 处窄化为未定义行为；这里同时锁住两层的防御。
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "json.h"
#include "schema.h"
#include "script.h"

namespace {

int g_failures = 0;

void expectTrue(const char* name, bool value) {
    if (!value) {
        std::printf("FAIL %s\n", name);
        ++g_failures;
    } else {
        std::printf("PASS %s\n", name);
    }
}

bool parseJson(const char* text, gjson::Value& document) {
    std::string error;
    if (!gjson::Parser(text).parse(document, error)) {
        std::printf("FAIL parse json: %s\n", error.c_str());
        ++g_failures;
        return false;
    }
    return true;
}

/// Schema 是否报错；firstError 保留第一条 error 的路径与文案，便于定位。
bool schemaRejects(const gjson::Value& document, std::string& firstError) {
    std::vector<SchemaIssue> issues;
    validateWithSchema(document, issues);
    for (const SchemaIssue& issue : issues) {
        if (issue.error) {
            firstError = issue.path + "：" + issue.message;
            return true;
        }
    }
    return false;
}

/// 解析层是否拒绝；gotError 必须含期望字段名，避免被别的错误"碰巧挡住"。
bool parseRejects(const gjson::Value& document, const char* field, std::string& gotError) {
    Script script;
    std::string error;
    if (parseScript(document, script, error)) {
        return false;
    }
    gotError = error;
    return error.find(field) != std::string::npos;
}

/// JSON 解析层自身的拒绝：这类输入 parseJson 必然失败，不能套用 expectRejected 的 Schema 断言。
bool jsonParseRejects(const char* json, std::string& gotError) {
    gjson::Value document;
    std::string error;
    if (gjson::Parser(json).parse(document, error)) {
        return false;
    }
    gotError = error;
    return true;
}

/// 越界用例：Schema 报错 + 解析层给出带字段名的错误（模拟绕过 Schema 直接调用）。
void expectRejected(const char* name, const char* json, const char* field) {
    gjson::Value document;
    if (!parseJson(json, document)) {
        return;
    }
    std::string schemaError;
    const bool schemaRejected = schemaRejects(document, schemaError);
    expectTrue((std::string(name) + "：Schema 拒绝").c_str(), schemaRejected);
    if (!schemaRejected) {
        std::printf("  Schema 未报错\n");
    }
    std::string parseError;
    const bool parseRejected = parseRejects(document, field, parseError);
    expectTrue((std::string(name) + "：解析层拒绝且文案含 " + field).c_str(), parseRejected);
    if (!parseRejected) {
        std::printf("  解析层文案：%s\n", parseError.empty() ? "（未拒绝）" : parseError.c_str());
    }
}

void testMoveCoordinateBounds() {
    expectRejected("move.x 超上界",
                   R"json({"version":1,"steps":[{"action":"move","x":100001,"y":0}]})json", "move.x");
    expectRejected("move.y 超下界",
                   R"json({"version":1,"steps":[{"action":"move","x":0,"y":-100001}]})json", "move.y");
    // P1-9 的原始触发值：1e10 能过 floor(n)==n，但必须被范围校验挡住。
    expectRejected("move.x 1e10",
                   R"json({"version":1,"steps":[{"action":"move","x":1e10,"y":0}]})json", "move.x");
}

void testDragPointBounds() {
    expectRejected("drag.from 分量超上界",
                   R"json({"version":1,"steps":[{"action":"drag","from":[100001,0],"to":[0,0]}]})json",
                   "drag.from[0]");
    expectRejected("drag.to 分量超下界",
                   R"json({"version":1,"steps":[{"action":"drag","from":[0,0],"to":[0,-100001]}]})json",
                   "drag.to[1]");
}

void testOptionPointBounds() {
    expectRejected(
        "options.autoMouse.spawn 分量超上界",
        R"json({"version":1,"options":{"autoMouse":{"enabled":true,"spawn":[100001,0]}},"steps":[{"action":"move","x":0,"y":0}]})json",
        "options.autoMouse.spawn[0]");
}

void testDurationBounds() {
    expectRejected("move.duration 超上界",
                   R"json({"version":1,"steps":[{"action":"move","x":0,"y":0,"duration":60001}]})json",
                   "duration");
    expectRejected("drag.duration 超上界",
                   R"json({"version":1,"steps":[{"action":"drag","from":[0,0],"to":[10,10],"duration":60001}]})json",
                   "duration");
    expectRejected("wait.ms 超上界",
                   R"json({"version":1,"steps":[{"action":"wait","ms":600001}]})json", "wait.ms");
    expectRejected("trace.duration 超上界",
                   R"json({"version":1,"steps":[{"action":"trace","type":"circle","duration":60001}]})json",
                   "trace.duration");
    expectRejected("chain part duration 超上界",
                   R"json({"version":1,"steps":[{"action":"trace","type":"chain","parts":[{"type":"circle","duration":60001}]}]})json",
                   "trace.duration");
}

void testSamplingBounds() {
    expectRejected("trace.segments 低于下界",
                   R"json({"version":1,"steps":[{"action":"trace","type":"circle","duration":800,"segments":1}]})json",
                   "trace.segments");
    expectRejected("trace.samples 低于下界",
                   R"json({"version":1,"steps":[{"action":"trace","type":"circle","duration":800,"samples":1}]})json",
                   "trace.samples");
    expectRejected("trace.repeat 超上界",
                   R"json({"version":1,"steps":[{"action":"trace","type":"circle","duration":800,"repeat":1001}]})json",
                   "trace.repeat");
    expectRejected("trace.approach 超上界",
                   R"json({"version":1,"steps":[{"action":"trace","type":"circle","duration":800,"approach":60001}]})json",
                   "trace.approach");
    expectRejected("scroll.dx 超上界",
                   R"json({"version":1,"steps":[{"action":"scroll","dx":101}]})json", "scroll.dx");
}

void testNonFiniteNumberRejected() {
    // P2-1：1e999 经 strtod 得到 inf，此前会被当成合法数字，再经 numberOr 流入窄化处（未定义行为）。
    // 现在必须由 JSON 解析层直接拒绝，文案要能指出位置与原始写法。
    std::string error;
    const bool rejected =
        jsonParseRejects(R"json({"version":1,"steps":[{"action":"move","x":1e999,"y":0}]})json", error);
    expectTrue("1e999 被 JSON 解析层拒绝", rejected);
    if (!rejected) {
        return;
    }
    expectTrue("1e999 文案带位置", error.find("位置 ") != std::string::npos);
    expectTrue("1e999 文案说明越界/非有限",
               error.find("越界") != std::string::npos || error.find("非有限") != std::string::npos);
    expectTrue("1e999 文案回显原始数字", error.find("1e999") != std::string::npos);
    std::printf("  解析层文案：%s\n", error.c_str());

    // 负向溢出同样要挡住；正常大数不能被误杀（1e308 仍在 double 范围内）。
    std::string negativeError;
    expectTrue("-1e999 被 JSON 解析层拒绝", jsonParseRejects(R"json({"n":-1e999})json", negativeError));
    gjson::Value normal;
    const bool normalParsed = parseJson(R"json({"n":1e308})json", normal);
    const gjson::Value* number = normal.find("n");
    expectTrue("1e308 仍被解析为有限数字",
               normalParsed && number != nullptr && number->kind == gjson::Value::Kind::Number &&
                   std::isfinite(number->number));
}

void testSamplesLowerBound() {
    // P2-5：schema 的 samples minimum 为 2（schema/script.schema.json:506），解析层必须按同一范围拒绝；
    // 缺省（不写 samples）仍以 0 表示“按 duration 自动”，不能被改成 2。
    const char* json =
        R"json({"version":1,"steps":[{"action":"trace","type":"circle","duration":800,"samples":1}]})json";
    gjson::Value document;
    if (!parseJson(json, document)) {
        return;
    }
    std::string schemaError;
    expectTrue("trace.samples=1：Schema 拒绝", schemaRejects(document, schemaError));
    std::string parseError;
    const bool parseRejected = parseRejects(document, "trace.samples", parseError);
    expectTrue("trace.samples=1：解析层拒绝且下界为 2",
               parseRejected && parseError.find("[2, 1000]") != std::string::npos);
    if (parseRejected) {
        std::printf("  解析层文案：%s\n", parseError.c_str());
    }

    gjson::Value autoDocument;
    if (!parseJson(R"json({"version":1,"steps":[{"action":"trace","type":"circle","duration":800}]})json",
                   autoDocument)) {
        return;
    }
    Script script;
    std::string autoError;
    if (!parseScript(autoDocument, script, autoError)) {
        std::printf("FAIL samples 缺省：解析层拒绝 %s\n", autoError.c_str());
        ++g_failures;
        return;
    }
    expectTrue("samples 缺省仍可解析（0 表示自动）",
               script.steps.size() == 1 && script.steps[0].trace.samples == 0);
}

void testFractionalIntegerStillRejected() {
    // 既有整数校验（floor(n)==n）不能被范围校验替换掉。
    gjson::Value document;
    if (!parseJson(R"json({"version":1,"steps":[{"action":"move","x":1.5,"y":0}]})json", document)) {
        return;
    }
    std::string schemaError;
    const bool rejected = schemaRejects(document, schemaError);
    expectTrue("move.x 非整数仍被 Schema 拒绝（floor(n)!=n）", rejected);
    if (rejected) {
        std::printf("  文案：%s\n", schemaError.c_str());
    }

    // 解析层同样要拒绝，不能把 1.5 静默截断成 1（绕过 Schema 的直接调用入口）。
    std::string parseError;
    const bool parseRejected = parseRejects(document, "move.x", parseError);
    expectTrue("move.x 非整数被解析层拒绝（整数兜底）", parseRejected);
    if (parseRejected) {
        std::printf("  解析层文案：%s\n", parseError.c_str());
    }

    gjson::Value pointDocument;
    if (parseJson(R"json({"version":1,"steps":[{"action":"drag","from":[0,0],"to":[1.5,0]}]})json",
                  pointDocument)) {
        std::string pointError;
        const bool pointRejected = parseRejects(pointDocument, "drag.to", pointError);
        expectTrue("drag.to 分量非整数被解析层拒绝", pointRejected);
        if (pointRejected) {
            std::printf("  解析层文案：%s\n", pointError.c_str());
        }
    }
}

void testLegalBoundsAccepted() {
    const char* json = R"json({
  "version": 1,
  "options": { "autoMouse": { "enabled": true, "spawn": [-100000, 100000], "maxCount": 16 } },
  "steps": [
    { "action": "move", "x": 100000, "y": -100000, "duration": 60000 },
    { "action": "drag", "from": [-100000, 100000], "to": [100000, -100000], "duration": 60000 },
    { "action": "wait", "ms": 600000 },
    { "action": "trace", "type": "circle", "duration": 60000, "segments": 4096, "samples": 2,
      "repeat": 1000, "approach": 60000 }
  ]
})json";
    gjson::Value document;
    if (!parseJson(json, document)) {
        return;
    }
    std::string schemaError;
    const bool schemaRejected = schemaRejects(document, schemaError);
    expectTrue("边界值：Schema 通过", !schemaRejected);
    if (schemaRejected) {
        std::printf("  文案：%s\n", schemaError.c_str());
    }
    Script script;
    std::string error;
    if (!parseScript(document, script, error)) {
        std::printf("FAIL 边界值：解析层拒绝 %s\n", error.c_str());
        ++g_failures;
        return;
    }
    expectTrue("边界值：解析层通过", true);
    if (script.steps.size() != 4) {
        std::printf("FAIL 边界值：步骤数 %zu != 4\n", script.steps.size());
        ++g_failures;
        return;
    }
    const Step& move = script.steps[0];
    expectTrue("move.x/y 边界取值", move.x == 100000 && move.y == -100000);
    expectTrue("move.duration 上界取值", move.duration == 60000.0);
    const Step& drag = script.steps[1];
    expectTrue("drag.from/to 边界取值",
               drag.from.has_value() && drag.from->x == -100000 && drag.from->y == 100000 &&
                   drag.to.x == 100000 && drag.to.y == -100000);
    expectTrue("wait.ms 上界取值", script.steps[2].ms == 600000.0);
    const TraceSpec& trace = script.steps[3].trace;
    expectTrue("trace 采样边界取值", trace.segments == 4096 && trace.samples == 2 && trace.repeat == 1000);
    expectTrue("trace.approach 上界取值", !trace.approachAuto && trace.approachMs == 60000.0);
    expectTrue("options.autoMouse.spawn 下界取值",
               script.options.autoMouse.spawn.has_value() && script.options.autoMouse.spawn->x == -100000 &&
                   script.options.autoMouse.spawn->y == 100000 && script.options.autoMouse.maxCount == 16);
}

}  // namespace

int main() {
    testMoveCoordinateBounds();
    testDragPointBounds();
    testOptionPointBounds();
    testDurationBounds();
    testSamplingBounds();
    testNonFiniteNumberRejected();
    testSamplesLowerBound();
    testFractionalIntegerStillRejected();
    testLegalBoundsAccepted();
    if (g_failures == 0) {
        std::printf("全部边界用例通过\n");
        return 0;
    }
    std::printf("共 %d 个断言失败\n", g_failures);
    return 1;
}
