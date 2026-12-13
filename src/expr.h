//! 轨迹函数表达式：自研词法/递归下降解析与求值，零第三方依赖。
//!
//! 表达式是纯函数：支持 + - * / % ^、括号、一元负号，以及一组数学函数。
//! 变量由调用方提供（x、t、theta、u 与 vars 常量）；编译期限制长度、节点数与
//! 嵌套深度，避免脚本用一条表达式拖垮构建。

#pragma once

#include <map>
#include <memory>
#include <string>

namespace exprlang {

/// 求值上下文；未使用的字段保持 0 即可。
struct Variables {
    double x = 0.0;
    double u = 0.0;  // 归一化参数 0..1
    double t = 0.0;
    double theta = 0.0;
    std::map<std::string, double> named;
};

class Program {
public:
    /// 编译表达式。失败时 error 形如“第 7 个字符：缺少右括号”。
    static std::shared_ptr<const Program> compile(const std::string& source,
                                                  const std::map<std::string, double>& named,
                                                  std::string& error);

    /// 求值；finite 为 false 表示结果非有限（NaN/Inf），不抛异常。
    double evaluate(const Variables& vars, bool& finite) const;

    const std::string& source() const;

    ~Program();

private:
    Program();
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace exprlang
