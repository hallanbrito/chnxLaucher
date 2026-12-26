#pragma once
// Minimal JSON parser (RFC 8259 subset sufficient for catalogs and
// Minecraft manifest.json files). No external dependency, host-testable.
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

namespace jsonmin {

struct Value {
    enum class Type { Null, Bool, Number, String, Array, Object };
    Type type = Type::Null;
    bool boolean = false;
    double number = 0;
    std::string str;
    std::vector<Value> array;
    std::map<std::string, Value> object;

    bool isObject() const { return type == Type::Object; }
    bool isArray() const { return type == Type::Array; }
    bool isString() const { return type == Type::String; }

    const Value* find(const std::string& key) const {
        if (type != Type::Object) return nullptr;
        auto it = object.find(key);
        return it == object.end() ? nullptr : &it->second;
    }
    std::string getString(const std::string& key, const std::string& fallback = "") const {
        const Value* v = find(key);
        return (v && v->isString()) ? v->str : fallback;
    }
};

class Parser {
public:
    explicit Parser(const std::string& text) : s_(text) {}

    bool parse(Value& out, std::string& error) {
        pos_ = 0;
        skipWs();
        if (!parseValue(out, 0)) { error = error_; return false; }
        skipWs();
        if (pos_ != s_.size()) { error = "conteudo extra apos o JSON na posicao " + std::to_string(pos_); return false; }
        return true;
    }

private:
    const std::string& s_;
    size_t pos_ = 0;
    std::string error_;

    bool fail(const std::string& msg) {
        error_ = msg + " (posicao " + std::to_string(pos_) + ")";
        return false;
    }
    void skipWs() {
        while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\n' || s_[pos_] == '\r')) pos_++;
    }
    bool consume(char c) {
        skipWs();
        if (pos_ < s_.size() && s_[pos_] == c) { pos_++; return true; }
        return false;
    }
    bool expectLiteral(const char* lit) {
        size_t n = std::string(lit).size();
        if (s_.compare(pos_, n, lit) == 0) { pos_ += n; return true; }
        return fail(std::string("esperado ") + lit);
    }
    static void appendUtf8(std::string& out, uint32_t cp) {
        if (cp < 0x80) out += static_cast<char>(cp);
        else if (cp < 0x800) {
            out += static_cast<char>(0xC0 | (cp >> 6));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else if (cp < 0x10000) {
            out += static_cast<char>(0xE0 | (cp >> 12));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        } else {
            out += static_cast<char>(0xF0 | (cp >> 18));
            out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
            out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
            out += static_cast<char>(0x80 | (cp & 0x3F));
        }
    }
    bool parseHex4(uint32_t& out) {
        if (pos_ + 4 > s_.size()) return fail("escape \\u incompleto");
        out = 0;
        for (int i = 0; i < 4; i++) {
            char c = s_[pos_++];
            out <<= 4;
            if (c >= '0' && c <= '9') out += static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') out += static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') out += static_cast<uint32_t>(c - 'A' + 10);
            else return fail("escape \\u invalido");
        }
        return true;
    }
    bool parseStringRaw(std::string& out) {
        if (pos_ >= s_.size() || s_[pos_] != '"') return fail("esperada string");
        pos_++;
        out.clear();
        while (pos_ < s_.size()) {
            unsigned char c = static_cast<unsigned char>(s_[pos_++]);
            if (c == '"') return true;
            if (c == '\\') {
                if (pos_ >= s_.size()) break;
                char e = s_[pos_++];
                switch (e) {
                    case '"': out += '"'; break;
                    case '\\': out += '\\'; break;
                    case '/': out += '/'; break;
                    case 'b': out += '\b'; break;
                    case 'f': out += '\f'; break;
                    case 'n': out += '\n'; break;
                    case 'r': out += '\r'; break;
                    case 't': out += '\t'; break;
                    case 'u': {
                        uint32_t cp = 0;
                        if (!parseHex4(cp)) return false;
                        if (cp >= 0xD800 && cp <= 0xDBFF) {
                            if (pos_ + 2 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                                pos_ += 2;
                                uint32_t lo = 0;
                                if (!parseHex4(lo)) return false;
                                if (lo >= 0xDC00 && lo <= 0xDFFF)
                                    cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                                else cp = 0xFFFD;
                            } else cp = 0xFFFD;
                        }
                        appendUtf8(out, cp);
                        break;
                    }
                    default: return fail("escape invalido em string");
                }
            } else {
                out += static_cast<char>(c);
            }
        }
        return fail("string nao terminada");
    }
    bool parseValue(Value& out, int depth) {
        if (depth > 64) return fail("JSON muito aninhado");
        skipWs();
        if (pos_ >= s_.size()) return fail("fim inesperado do JSON");
        char c = s_[pos_];
        if (c == '{') {
            pos_++;
            out.type = Value::Type::Object;
            skipWs();
            if (consume('}')) return true;
            while (true) {
                skipWs();
                std::string key;
                if (!parseStringRaw(key)) return false;
                if (!consume(':')) return fail("esperado ':' em objeto");
                Value v;
                if (!parseValue(v, depth + 1)) return false;
                out.object[key] = std::move(v);
                if (consume('}')) return true;
                if (!consume(',')) return fail("esperado ',' ou '}' em objeto");
            }
        }
        if (c == '[') {
            pos_++;
            out.type = Value::Type::Array;
            skipWs();
            if (consume(']')) return true;
            while (true) {
                Value v;
                if (!parseValue(v, depth + 1)) return false;
                out.array.push_back(std::move(v));
                if (consume(']')) return true;
                if (!consume(',')) return fail("esperado ',' ou ']' em array");
            }
        }
        if (c == '"') {
            out.type = Value::Type::String;
            return parseStringRaw(out.str);
        }
        if (c == 't') { if (!expectLiteral("true")) return false; out.type = Value::Type::Bool; out.boolean = true; return true; }
        if (c == 'f') { if (!expectLiteral("false")) return false; out.type = Value::Type::Bool; out.boolean = false; return true; }
        if (c == 'n') { if (!expectLiteral("null")) return false; out.type = Value::Type::Null; return true; }
        // Number (also tolerates Minecraft-style comments? No: strict here;
        // manifest files with comments are pre-processed by the installer).
        size_t start = pos_;
        if (pos_ < s_.size() && s_[pos_] == '-') pos_++;
        bool any = false;
        while (pos_ < s_.size() && (std::isdigit(static_cast<unsigned char>(s_[pos_])) ||
               s_[pos_] == '.' || s_[pos_] == 'e' || s_[pos_] == 'E' ||
               s_[pos_] == '+' || s_[pos_] == '-')) { pos_++; any = true; }
        if (!any) return fail("valor JSON invalido");
        {
            std::string numText = s_.substr(start, pos_ - start);
            char* endPtr = nullptr;
            out.number = std::strtod(numText.c_str(), &endPtr);
            if (endPtr == numText.c_str() || *endPtr != '\0')
                return fail("numero invalido");
        }
        out.type = Value::Type::Number;
        return true;
    }
};

inline bool parse(const std::string& text, Value& out, std::string& error) {
    return Parser(text).parse(out, error);
}

// Minecraft manifests in the wild sometimes contain // comments and trailing
// commas. Strip comments outside strings so the strict parser can read them.
inline std::string stripComments(const std::string& in) {
    std::string out;
    out.reserve(in.size());
    bool inStr = false, esc = false;
    for (size_t i = 0; i < in.size(); i++) {
        char c = in[i];
        if (inStr) {
            out += c;
            if (esc) esc = false;
            else if (c == '\\') esc = true;
            else if (c == '"') inStr = false;
            continue;
        }
        if (c == '"') { inStr = true; out += c; continue; }
        if (c == '/' && i + 1 < in.size() && in[i + 1] == '/') {
            while (i < in.size() && in[i] != '\n') i++;
            if (i < in.size()) out += '\n';
            continue;
        }
        if (c == '/' && i + 1 < in.size() && in[i + 1] == '*') {
            i += 2;
            while (i + 1 < in.size() && !(in[i] == '*' && in[i + 1] == '/')) i++;
            i += 1;
            continue;
        }
        out += c;
    }
    return out;
}

} // namespace jsonmin
