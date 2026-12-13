#include "expr.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdlib>
#include <functional>
#include <string>
#include <vector>

namespace exprlang {
namespace {

constexpr std::size_t kMaxSourceLength = 4096;
constexpr std::size_t kMaxNodes = 2048;
constexpr int kMaxDepth = 64;

constexpr double kPi = 3.14159265358979323846;
constexpr double kTau = 6.28318530717958647692;
constexpr double kE = 2.71828182845904523536;

struct Node {
    enum class Kind { Number, Variable, Unary, Binary, Call };
    Kind kind = Kind::Number;
    double number = 0.0;
    std::string name;
    char op = 0;
    std::vector<std::shared_ptr<const Node>> args;
};

std::string positionError(std::size_t position, const std::string& message) {
    return "第 " + std::to_string(position + 1) + " 个字符：" + message;
}

int functionArity(const std::string& name) {
    if (name == "sin" || name == "cos" || name == "tan" || name == "asin" || name == "acos" ||
        name == "atan" || name == "sinh" || name == "cosh" || name == "tanh" || name == "exp" ||
        name == "log" || name == "ln" || name == "log2" || name == "log10" || name == "sqrt" ||
        name == "abs" ||
        name == "floor" || name == "ceil" || name == "round" || name == "sign") {
        return 1;
    }
    if (name == "atan2" || name == "pow" || name == "min" || name == "max" || name == "mod") {
        return 2;
    }
    if (name == "clamp" || name == "lerp" || name == "smoothstep") {
        return 3;
    }
    return -1;
}

bool isReservedVariable(const std::string& name) {
    return name == "x" || name == "u" || name == "t" || name == "theta" || name == "pi" ||
           name == "tau" || name == "e";
}

bool isIdentifierStart(char c) {
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_';
}

bool isIdentifierChar(char c) {
    return isIdentifierStart(c) || (c >= '0' && c <= '9');
}

struct Token {
    enum class Kind { Number, Identifier, Operator, LeftParen, RightParen, Comma, End };
    Kind kind = Kind::End;
    double number = 0.0;
    std::string text;
    std::size_t position = 0;
};

class Lexer {
public:
    explicit Lexer(const std::string& source) : source_(source) {}

    bool tokenize(std::vector<Token>& tokens, std::string& error) {
        std::size_t index = 0;
        while (index < source_.size()) {
            const char c = source_[index];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++index;
                continue;
            }
            Token token;
            token.position = index;
            if (c >= '0' && c <= '9') {
                if (!readNumber(index, token, error)) return false;
            } else if (c == '.' && index + 1 < source_.size() && source_[index + 1] >= '0' &&
                       source_[index + 1] <= '9') {
                if (!readNumber(index, token, error)) return false;
            } else if (isIdentifierStart(c)) {
                const std::size_t begin = index;
                while (index < source_.size() && isIdentifierChar(source_[index])) ++index;
                token.kind = Token::Kind::Identifier;
                token.text = source_.substr(begin, index - begin);
            } else if (c == '+' || c == '-' || c == '*' || c == '/' || c == '%' || c == '^') {
                token.kind = Token::Kind::Operator;
                token.text = std::string(1, c);
                ++index;
            } else if (c == '(') {
                token.kind = Token::Kind::LeftParen;
                ++index;
            } else if (c == ')') {
                token.kind = Token::Kind::RightParen;
                ++index;
            } else if (c == ',') {
                token.kind = Token::Kind::Comma;
                ++index;
            } else {
                error = positionError(index, std::string("无法识别的字符 \"") + c + "\"");
                return false;
            }
            tokens.push_back(token);
        }
        Token end;
        end.kind = Token::Kind::End;
        end.position = source_.size();
        tokens.push_back(end);
        return true;
    }

private:
    bool readNumber(std::size_t& index, Token& token, std::string& error) {
        const std::size_t begin = index;
        bool seenDot = false;
        while (index < source_.size()) {
            const char c = source_[index];
            if (c >= '0' && c <= '9') {
                ++index;
            } else if (c == '.' && !seenDot) {
                seenDot = true;
                ++index;
            } else {
                break;
            }
        }
        if (index < source_.size() && (source_[index] == 'e' || source_[index] == 'E')) {
            const std::size_t exponent = index;
            ++index;
            if (index < source_.size() && (source_[index] == '+' || source_[index] == '-')) ++index;
            const std::size_t digits = index;
            while (index < source_.size() && source_[index] >= '0' && source_[index] <= '9') ++index;
            if (digits == index) {
                error = positionError(exponent, "指数缺少数字");
                return false;
            }
        }
        try {
            token.kind = Token::Kind::Number;
            token.number = std::stod(source_.substr(begin, index - begin));
        } catch (...) {
            error = positionError(begin, "数字无法解析");
            return false;
        }
        return true;
    }

    const std::string& source_;
};

class Parser {
public:
    Parser(const std::vector<Token>& tokens, const std::map<std::string, double>& named)
        : tokens_(tokens), named_(named) {}

    std::shared_ptr<const Node> parse(std::string& error) {
        std::shared_ptr<const Node> root = parseExpression(error);
        if (root == nullptr) return nullptr;
        if (peek().kind != Token::Kind::End) {
            error = positionError(peek().position, "多余的字符 \"" + describe(peek()) + "\"");
            return nullptr;
        }
        return root;
    }

    std::size_t nodeCount() const { return nodeCount_; }

private:
    const Token& peek() const { return tokens_[index_]; }
    const Token& take() { return tokens_[index_++]; }

    static std::string describe(const Token& token) {
        if (token.kind == Token::Kind::End) return "结尾";
        if (!token.text.empty()) return token.text;
        return std::to_string(token.position + 1);
    }

    std::shared_ptr<const Node> makeNode(Node::Kind kind, std::size_t position, std::string& error) {
        if (nodeCount_ >= kMaxNodes) {
            error = positionError(position, "表达式节点过多（上限 2048）");
            return nullptr;
        }
        ++nodeCount_;
        auto node = std::make_shared<Node>();
        node->kind = kind;
        return node;
    }

    bool enterDepth(std::size_t position, std::string& error) {
        if (++depth_ > kMaxDepth) {
            error = positionError(position, "表达式嵌套过深（上限 64 层）");
            return false;
        }
        return true;
    }
    void leaveDepth() { --depth_; }

    std::shared_ptr<const Node> parseExpression(std::string& error) {
        if (!enterDepth(peek().position, error)) return nullptr;
        std::shared_ptr<const Node> left = parseTerm(error);
        while (left != nullptr && peek().kind == Token::Kind::Operator &&
               (peek().text == "+" || peek().text == "-")) {
            const char op = take().text[0];
            std::shared_ptr<const Node> right = parseTerm(error);
            if (right == nullptr) return nullptr;
            auto node = makeNode(Node::Kind::Binary, peek().position, error);
            if (node == nullptr) return nullptr;
            auto owned = std::const_pointer_cast<Node>(node);
            owned->op = op;
            owned->args = {left, right};
            left = owned;
        }
        leaveDepth();
        return left;
    }

    std::shared_ptr<const Node> parseTerm(std::string& error) {
        std::shared_ptr<const Node> left = parseUnary(error);
        while (left != nullptr && peek().kind == Token::Kind::Operator &&
               (peek().text == "*" || peek().text == "/" || peek().text == "%")) {
            const char op = take().text[0];
            std::shared_ptr<const Node> right = parseUnary(error);
            if (right == nullptr) return nullptr;
            auto node = makeNode(Node::Kind::Binary, peek().position, error);
            if (node == nullptr) return nullptr;
            auto owned = std::const_pointer_cast<Node>(node);
            owned->op = op;
            owned->args = {left, right};
            left = owned;
        }
        return left;
    }

    std::shared_ptr<const Node> parseUnary(std::string& error) {
        if (!enterDepth(peek().position, error)) return nullptr;
        if (peek().kind == Token::Kind::Operator &&
            (peek().text == "+" || peek().text == "-")) {
            const char op = take().text[0];
            std::shared_ptr<const Node> operand = parseUnary(error);
            if (operand == nullptr) return nullptr;
            auto node = makeNode(Node::Kind::Unary, peek().position, error);
            if (node == nullptr) return nullptr;
            auto owned = std::const_pointer_cast<Node>(node);
            owned->op = op;
            owned->args = {operand};
            leaveDepth();
            return owned;
        }
        leaveDepth();
        return parsePower(error);
    }

    std::shared_ptr<const Node> parsePower(std::string& error) {
        std::shared_ptr<const Node> base = parsePrimary(error);
        if (base == nullptr) return nullptr;
        if (peek().kind == Token::Kind::Operator && peek().text == "^") {
            take();
            std::shared_ptr<const Node> exponent = parseUnary(error);
            if (exponent == nullptr) return nullptr;
            auto node = makeNode(Node::Kind::Binary, peek().position, error);
            if (node == nullptr) return nullptr;
            auto owned = std::const_pointer_cast<Node>(node);
            owned->op = '^';
            owned->args = {base, exponent};
            return owned;
        }
        return base;
    }

    std::shared_ptr<const Node> parsePrimary(std::string& error) {
        const Token& token = peek();
        if (token.kind == Token::Kind::Number) {
            const Token number = take();
            auto node = makeNode(Node::Kind::Number, number.position, error);
            if (node == nullptr) return nullptr;
            std::const_pointer_cast<Node>(node)->number = number.number;
            return node;
        }
        if (token.kind == Token::Kind::LeftParen) {
            take();
            std::shared_ptr<const Node> inner = parseExpression(error);
            if (inner == nullptr) return nullptr;
            if (peek().kind != Token::Kind::RightParen) {
                error = positionError(peek().position, "缺少右括号");
                return nullptr;
            }
            take();
            return inner;
        }
        if (token.kind == Token::Kind::Identifier) {
            const Token identifier = take();
            const std::string& name = identifier.text;
            if (peek().kind == Token::Kind::LeftParen) {
                const int arity = functionArity(name);
                if (arity < 0) {
                    error = positionError(identifier.position, "未知函数：" + name);
                    return nullptr;
                }
                take();
                auto node = makeNode(Node::Kind::Call, identifier.position, error);
                if (node == nullptr) return nullptr;
                auto owned = std::const_pointer_cast<Node>(node);
                owned->name = name;
                if (peek().kind != Token::Kind::RightParen) {
                    while (true) {
                        std::shared_ptr<const Node> argument = parseExpression(error);
                        if (argument == nullptr) return nullptr;
                        owned->args.push_back(argument);
                        if (peek().kind == Token::Kind::Comma) {
                            take();
                            continue;
                        }
                        break;
                    }
                }
                if (peek().kind != Token::Kind::RightParen) {
                    error = positionError(peek().position, "缺少右括号");
                    return nullptr;
                }
                take();
                if (static_cast<int>(owned->args.size()) != arity) {
                    error = positionError(identifier.position,
                                          "函数 " + name + " 需要 " +
                                              std::to_string(arity) + " 个参数，实际 " +
                                              std::to_string(owned->args.size()) + " 个");
                    return nullptr;
                }
                return owned;
            }
            if (!isReservedVariable(name) && named_.find(name) == named_.end()) {
                error = positionError(identifier.position, "未知变量：" + name);
                return nullptr;
            }
            auto node = makeNode(Node::Kind::Variable, identifier.position, error);
            if (node == nullptr) return nullptr;
            std::const_pointer_cast<Node>(node)->name = name;
            return node;
        }
        if (token.kind == Token::Kind::End) {
            error = positionError(token.position, "表达式不完整");
        } else if (token.kind == Token::Kind::RightParen) {
            error = positionError(token.position, "多余的右括号");
        } else {
            error = positionError(token.position, "这里需要一个值");
        }
        return nullptr;
    }

    const std::vector<Token>& tokens_;
    const std::map<std::string, double>& named_;
    std::size_t index_ = 0;
    std::size_t nodeCount_ = 0;
    int depth_ = 0;
};

double evaluateNode(const Node& node, const Variables& vars, bool& finite) {
    switch (node.kind) {
        case Node::Kind::Number:
            return node.number;
        case Node::Kind::Variable: {
            if (node.name == "x") return vars.x;
            if (node.name == "u") return vars.u;
            if (node.name == "t") return vars.t;
            if (node.name == "theta") return vars.theta;
            if (node.name == "pi") return kPi;
            if (node.name == "tau") return kTau;
            if (node.name == "e") return kE;
            const auto found = vars.named.find(node.name);
            return found == vars.named.end() ? 0.0 : found->second;
        }
        case Node::Kind::Unary: {
            const double value = evaluateNode(*node.args[0], vars, finite);
            return node.op == '-' ? -value : value;
        }
        case Node::Kind::Binary: {
            const double left = evaluateNode(*node.args[0], vars, finite);
            const double right = evaluateNode(*node.args[1], vars, finite);
            switch (node.op) {
                case '+': return left + right;
                case '-': return left - right;
                case '*': return left * right;
                case '/': return left / right;
                case '%': return std::fmod(left, right);
                case '^': return std::pow(left, right);
                default: return 0.0;
            }
        }
        case Node::Kind::Call: {
            std::vector<double> values;
            values.reserve(node.args.size());
            for (const auto& argument : node.args) {
                values.push_back(evaluateNode(*argument, vars, finite));
            }
            const std::string& name = node.name;
            const double a = values.empty() ? 0.0 : values[0];
            if (name == "sin") return std::sin(a);
            if (name == "cos") return std::cos(a);
            if (name == "tan") return std::tan(a);
            if (name == "asin") return std::asin(a);
            if (name == "acos") return std::acos(a);
            if (name == "atan") return std::atan(a);
            if (name == "atan2") return std::atan2(values[0], values[1]);
            if (name == "sinh") return std::sinh(a);
            if (name == "cosh") return std::cosh(a);
            if (name == "tanh") return std::tanh(a);
            if (name == "exp") return std::exp(a);
            if (name == "log" || name == "ln") return std::log(a);
            if (name == "log2") return std::log2(a);
            if (name == "log10") return std::log10(a);
            if (name == "sqrt") return std::sqrt(a);
            if (name == "abs") return std::fabs(a);
            if (name == "pow") return std::pow(values[0], values[1]);
            if (name == "min") return std::min(values[0], values[1]);
            if (name == "max") return std::max(values[0], values[1]);
            if (name == "floor") return std::floor(a);
            if (name == "ceil") return std::ceil(a);
            if (name == "round") return std::round(a);
            if (name == "sign") return (a > 0.0) - (a < 0.0);
            if (name == "clamp") return std::clamp(values[0], values[1], values[2]);
            if (name == "mod") return std::fmod(values[0], values[1]);
            if (name == "lerp") return values[0] + (values[1] - values[0]) * values[2];
            if (name == "smoothstep") {
                const double x = std::clamp((values[2] - values[0]) / (values[1] - values[0]), 0.0, 1.0);
                return x * x * (3.0 - 2.0 * x);
            }
            return 0.0;
        }
    }
    return 0.0;
}

}  // namespace

struct Program::Impl {
    std::shared_ptr<const Node> root;
    std::string source;
};

Program::Program() : impl_(std::make_unique<Impl>()) {}
Program::~Program() = default;

std::shared_ptr<const Program> Program::compile(const std::string& source,
                                                const std::map<std::string, double>& named,
                                                std::string& error) {
    if (source.empty()) {
        error = "表达式为空";
        return nullptr;
    }
    if (source.size() > kMaxSourceLength) {
        error = "表达式长度超过上限 4096 字符";
        return nullptr;
    }
    for (const auto& entry : named) {
        if (isReservedVariable(entry.first)) {
            error = "vars 不能覆盖内置变量：" + entry.first;
            return nullptr;
        }
        if (functionArity(entry.first) >= 0) {
            error = "vars 不能使用函数名：" + entry.first;
            return nullptr;
        }
    }
    std::vector<Token> tokens;
    if (!Lexer(source).tokenize(tokens, error)) return nullptr;
    Parser parser(tokens, named);
    std::shared_ptr<const Node> root = parser.parse(error);
    if (root == nullptr) return nullptr;
    std::shared_ptr<Program> program(new Program());
    program->impl_->root = root;
    program->impl_->source = source;
    return program;
}

double Program::evaluate(const Variables& vars, bool& finite) const {
    if (!impl_->root) {
        finite = false;
        return 0.0;
    }
    const double value = evaluateNode(*impl_->root, vars, finite);
    finite = std::isfinite(value);
    return finite ? value : 0.0;
}

const std::string& Program::source() const { return impl_->source; }

}  // namespace exprlang
