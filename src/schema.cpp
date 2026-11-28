#include "schema.h"

#include "script_schema.inc"

#include <cmath>
#include <cstdlib>
#include <regex>

namespace {

const char* kindName(gjson::Value::Kind kind) {
    switch (kind) {
        case gjson::Value::Kind::Null: return "null";
        case gjson::Value::Kind::Boolean: return "boolean";
        case gjson::Value::Kind::Number: return "number";
        case gjson::Value::Kind::String: return "string";
        case gjson::Value::Kind::Array: return "array";
        case gjson::Value::Kind::Object: return "object";
    }
    return "unknown";
}

bool typeMatches(const std::string& type, const gjson::Value& node) {
    using Kind = gjson::Value::Kind;
    if (type == "object") return node.kind == Kind::Object;
    if (type == "array") return node.kind == Kind::Array;
    if (type == "string") return node.kind == Kind::String;
    if (type == "boolean") return node.kind == Kind::Boolean;
    if (type == "null") return node.kind == Kind::Null;
    if (type == "number") return node.kind == Kind::Number;
    if (type == "integer") {
        return node.kind == Kind::Number && std::floor(node.number) == node.number;
    }
    return true;
}

void appendPath(std::string& path, const std::string& key) {
    path.push_back('.');
    path += key;
}

bool jsonEqual(const gjson::Value& a, const gjson::Value& b) {
    if (a.kind != b.kind) {
        return false;
    }
    switch (a.kind) {
        case gjson::Value::Kind::Null: return true;
        case gjson::Value::Kind::Boolean: return a.boolean == b.boolean;
        case gjson::Value::Kind::Number: return a.number == b.number;
        case gjson::Value::Kind::String: return a.text == b.text;
        case gjson::Value::Kind::Array: {
            if (a.items.size() != b.items.size()) return false;
            for (std::size_t i = 0; i < a.items.size(); ++i) {
                if (!jsonEqual(a.items[i], b.items[i])) return false;
            }
            return true;
        }
        case gjson::Value::Kind::Object: {
            if (a.members.size() != b.members.size()) return false;
            for (const auto& member : a.members) {
                const gjson::Value* other = b.find(member.first.c_str());
                if (other == nullptr || !jsonEqual(member.second, *other)) return false;
            }
            return true;
        }
    }
    return false;
}

int utf8Length(const std::string& text) {
    int count = 0;
    for (unsigned char c : text) {
        if ((c & 0xC0) != 0x80) {
            ++count;
        }
    }
    return count;
}

const gjson::Value* resolveRef(const gjson::Value& root, const std::string& ref) {
    if (ref.rfind("#/", 0) != 0) {
        return nullptr;
    }
    const gjson::Value* current = &root;
    std::size_t start = 2;
    while (start <= ref.size()) {
        const std::size_t slash = ref.find('/', start);
        const std::string token = ref.substr(start, slash == std::string::npos ? std::string::npos
                                                                              : slash - start);
        if (current->kind != gjson::Value::Kind::Object) {
            return nullptr;
        }
        current = current->find(token.c_str());
        if (current == nullptr) {
            return nullptr;
        }
        if (slash == std::string::npos) {
            break;
        }
        start = slash + 1;
    }
    return current;
}


const gjson::Value* actionConstOf(const gjson::Value& option, const gjson::Value& root) {
    const gjson::Value* resolved = &option;
    if (const gjson::Value* ref = option.find("$ref");
        ref != nullptr && ref->kind == gjson::Value::Kind::String) {
        resolved = resolveRef(root, ref->text);
    }
    if (resolved == nullptr) {
        return nullptr;
    }
    const gjson::Value* properties = resolved->find("properties");
    if (properties == nullptr) {
        return nullptr;
    }
    const gjson::Value* action = properties->find("action");
    if (action == nullptr) {
        return nullptr;
    }
    const gjson::Value* constant = action->find("const");
    return constant != nullptr && constant->kind == gjson::Value::Kind::String ? constant : nullptr;
}

void validateNode(const gjson::Value& schema, const gjson::Value& node, const gjson::Value& root,
                  const std::string& path, std::vector<SchemaIssue>& issues, int depth);

bool trySubschema(const gjson::Value& schema, const gjson::Value& node, const gjson::Value& root,
                  const std::string& path) {
    std::vector<SchemaIssue> ignored;
    validateNode(schema, node, root, path, ignored, 0);
    return ignored.empty();
}

void fail(std::vector<SchemaIssue>& issues, const std::string& path, const std::string& message) {
    issues.push_back(SchemaIssue{true, path, message});
}

void validateNode(const gjson::Value& schema, const gjson::Value& node, const gjson::Value& root,
                  const std::string& path, std::vector<SchemaIssue>& issues, int depth) {
    if (depth > 64 || schema.kind != gjson::Value::Kind::Object) {
        return;
    }

    if (const gjson::Value* ref = schema.find("$ref"); ref != nullptr &&
                                                       ref->kind == gjson::Value::Kind::String) {
        if (const gjson::Value* resolved = resolveRef(root, ref->text)) {
            validateNode(*resolved, node, root, path, issues, depth + 1);
        }
        return;
    }

    if (const gjson::Value* type = schema.find("type"); type != nullptr) {
        bool matched = false;
        if (type->kind == gjson::Value::Kind::String) {
            matched = typeMatches(type->text, node);
            if (!matched) {
                fail(issues, path, std::string("类型应为 ") + type->text + "，实际是 " +
                                     kindName(node.kind));
                return;
            }
        } else if (type->kind == gjson::Value::Kind::Array) {
            for (const auto& option : type->items) {
                if (typeMatches(option.text, node)) {
                    matched = true;
                    break;
                }
            }
            if (!matched) {
                fail(issues, path, "类型不匹配");
                return;
            }
        }
    }

    if (const gjson::Value* value = schema.find("enum"); value != nullptr) {
        bool found = false;
        for (const auto& option : value->items) {
            if (jsonEqual(option, node)) {
                found = true;
                break;
            }
        }
        if (!found) {
            fail(issues, path, "取值不在允许的枚举范围内");
        }
    }

    if (const gjson::Value* value = schema.find("const"); value != nullptr) {
        if (!jsonEqual(*value, node)) {
            fail(issues, path, "取值必须等于固定值");
        }
    }

    if (node.kind == gjson::Value::Kind::Number) {
        if (const gjson::Value* value = schema.find("minimum"); value != nullptr &&
                                                                 value->kind == gjson::Value::Kind::Number) {
            if (node.number < value->number) {
                fail(issues, path, "数值小于最小值");
            }
        }
        if (const gjson::Value* value = schema.find("maximum"); value != nullptr &&
                                                                 value->kind == gjson::Value::Kind::Number) {
            if (node.number > value->number) {
                fail(issues, path, "数值大于最大值");
            }
        }
    }

    if (node.kind == gjson::Value::Kind::String) {
        const int length = utf8Length(node.text);
        if (const gjson::Value* value = schema.find("minLength"); value != nullptr &&
                                                                  value->kind == gjson::Value::Kind::Number) {
            if (length < static_cast<int>(value->number)) {
                fail(issues, path, "字符串长度不足");
            }
        }
        if (const gjson::Value* value = schema.find("maxLength"); value != nullptr &&
                                                                  value->kind == gjson::Value::Kind::Number) {
            if (length > static_cast<int>(value->number)) {
                fail(issues, path, "字符串长度超出上限");
            }
        }
        if (const gjson::Value* value = schema.find("pattern"); value != nullptr &&
                                                                 value->kind == gjson::Value::Kind::String) {
            try {
                const std::regex pattern(value->text, std::regex::ECMAScript);
                if (!std::regex_match(node.text, pattern)) {
                    fail(issues, path, "字符串不符合格式要求");
                }
            } catch (const std::regex_error&) {
                // schema 本身写错时不阻断用户脚本。
            }
        }
    }

    if (node.kind == gjson::Value::Kind::Array) {
        if (const gjson::Value* prefix = schema.find("prefixItems"); prefix != nullptr &&
                                                                      prefix->kind == gjson::Value::Kind::Array) {
            const std::size_t count = std::min(prefix->items.size(), node.items.size());
            for (std::size_t i = 0; i < count; ++i) {
                validateNode(prefix->items[i], node.items[i], root,
                             path + "[" + std::to_string(i) + "]", issues, depth + 1);
            }
        }
        if (const gjson::Value* items = schema.find("items"); items != nullptr) {
            if (items->kind == gjson::Value::Kind::Boolean && !items->boolean) {
                const std::size_t allowed = schema.find("prefixItems") != nullptr
                                                ? schema.find("prefixItems")->items.size()
                                                : 0;
                if (node.items.size() > allowed) {
                    fail(issues, path, "数组元素过多");
                }
            } else if (items->kind == gjson::Value::Kind::Object) {
                const std::size_t skip = schema.find("prefixItems") != nullptr
                                             ? schema.find("prefixItems")->items.size()
                                             : 0;
                for (std::size_t i = skip; i < node.items.size(); ++i) {
                    validateNode(*items, node.items[i], root,
                                 path + "[" + std::to_string(i) + "]", issues, depth + 1);
                }
            }
        }
        if (const gjson::Value* value = schema.find("minItems"); value != nullptr &&
                                                                  value->kind == gjson::Value::Kind::Number) {
            if (node.items.size() < static_cast<std::size_t>(value->number)) {
                fail(issues, path, "数组元素过少");
            }
        }
        if (const gjson::Value* value = schema.find("maxItems"); value != nullptr &&
                                                                  value->kind == gjson::Value::Kind::Number) {
            if (node.items.size() > static_cast<std::size_t>(value->number)) {
                fail(issues, path, "数组元素过多");
            }
        }
    }

    if (node.kind == gjson::Value::Kind::Object) {
        if (const gjson::Value* required = schema.find("required"); required != nullptr &&
                                                                      required->kind == gjson::Value::Kind::Array) {
            for (const auto& name : required->items) {
                if (node.find(name.text.c_str()) == nullptr) {
                    std::string memberPath = path;
                    appendPath(memberPath, name.text);
                    fail(issues, memberPath, "缺少必填字段 " + name.text);
                }
            }
        }
        if (const gjson::Value* properties = schema.find("properties"); properties != nullptr &&
                                                                          properties->kind == gjson::Value::Kind::Object) {
            for (const auto& property : properties->members) {
                if (const gjson::Value* value = node.find(property.first.c_str())) {
                    std::string memberPath = path;
                    appendPath(memberPath, property.first);
                    validateNode(property.second, *value, root, memberPath, issues, depth + 1);
                }
            }
        }
        if (const gjson::Value* additional = schema.find("additionalProperties"); additional != nullptr) {
            if (additional->kind == gjson::Value::Kind::Boolean && !additional->boolean) {
                for (const auto& member : node.members) {
                    bool known = false;
                    if (const gjson::Value* properties = schema.find("properties")) {
                        known = properties->find(member.first.c_str()) != nullptr;
                    }
                    if (!known) {
                        std::string memberPath = path;
                        appendPath(memberPath, member.first);
                        fail(issues, memberPath, "不认识的字段 " + member.first);
                    }
                }
            }
        }
    }

    if (const gjson::Value* anyOf = schema.find("anyOf"); anyOf != nullptr &&
                                                           anyOf->kind == gjson::Value::Kind::Array) {
        bool passed = false;
        for (const auto& option : anyOf->items) {
            if (trySubschema(option, node, root, path)) {
                passed = true;
                break;
            }
        }
        if (!passed) {
            fail(issues, path, "不符合任何一种允许的写法");
        }
    }

    if (const gjson::Value* oneOf = schema.find("oneOf"); oneOf != nullptr &&
                                                           oneOf->kind == gjson::Value::Kind::Array) {
        // 动作联合：按 action 直接选分支，错误信息才能落到具体字段上。
        const gjson::Value* action = node.find("action");
        bool actionUnion = false;
        for (const auto& option : oneOf->items) {
            if (actionConstOf(option, root) != nullptr) {
                actionUnion = true;
                break;
            }
        }
        if (actionUnion && action != nullptr && action->kind == gjson::Value::Kind::String) {
            for (const auto& option : oneOf->items) {
                const gjson::Value* constant = actionConstOf(option, root);
                if (constant != nullptr && constant->text == action->text) {
                    validateNode(option, node, root, path, issues, depth + 1);
                    return;
                }
            }
            fail(issues, path, "未知动作 " + action->text);
            return;
        }

        int passed = 0;
        std::string firstMessage;
        for (const auto& option : oneOf->items) {
            std::vector<SchemaIssue> branch;
            validateNode(option, node, root, path, branch, depth + 1);
            if (branch.empty()) {
                ++passed;
            } else if (firstMessage.empty()) {
                firstMessage = branch.front().message;
            }
        }
        if (passed != 1) {
            fail(issues, path, "必须且只能匹配一种写法" +
                                   (firstMessage.empty() ? std::string() : "：" + firstMessage));
        }
    }
}

}  // namespace

void validateDocument(const gjson::Value& schema, const gjson::Value& instance,
                      std::vector<SchemaIssue>& issues) {
    validateNode(schema, instance, schema, "$", issues, 0);
}

void validateWithSchema(const gjson::Value& instance, std::vector<SchemaIssue>& issues) {
    gjson::Value schema;
    std::string error;
    if (!gjson::Parser(kScriptSchema).parse(schema, error)) {
        issues.push_back(SchemaIssue{true, "$", "内嵌 Schema 无法解析：" + error});
        return;
    }
    validateDocument(schema, instance, issues);
}
