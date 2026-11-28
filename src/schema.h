//! JSON Schema 2020-12 子集校验。
//!
//! 覆盖 `schema/script.schema.json` 实际用到的关键字：
//! $ref/$defs、type、enum、const、oneOf/anyOf、required、properties、
//! additionalProperties、items/prefixItems、minItems/maxItems、minimum/maximum、
//! minLength/maxLength、pattern。

#pragma once

#include <string>
#include <vector>

#include "json.h"

struct SchemaIssue {
    bool error = true;
    std::string path;
    std::string message;
};

/// 校验整份文档；issues 会追加错误（顺序为遍历顺序）。
void validateDocument(const gjson::Value& schema, const gjson::Value& instance,
                      std::vector<SchemaIssue>& issues);

/// 便捷入口：解析内嵌 schema 后校验。
void validateWithSchema(const gjson::Value& instance, std::vector<SchemaIssue>& issues);
