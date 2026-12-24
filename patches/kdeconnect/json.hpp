// Minimal JSON reader and string quoting: just what KDE Connect packets need.
#pragma once
#include <cstdint>
#include <cstdlib>
#include <cstdio>
#include <map>
#include <string>

namespace json {
struct Value {
  enum Type { kNull, kBool, kNumber, kString, kArray, kObject } type = kNull;
  std::string s;  // string contents, or the number / bool as written
  std::map<std::string, Value> o;
  const Value& operator[](const std::string& key) const {
    static const Value none;
    auto it = o.find(key);
    return it == o.end() ? none : it->second;
  }
  std::string str() const { return type == kString ? s : std::string(); }
  long long num(long long fallback = 0) const {
    return type == kNumber ? strtoll(s.c_str(), nullptr, 10) : fallback;
  }
  bool truth() const { return type == kBool && s == "true"; }
};

class Parser {
 public:
  explicit Parser(const std::string& text) : t_(text) {}
  bool Parse(Value& out) {
    if (!Read(out, 0)) return false;
    Space();
    return at_ == t_.size();
  }

 private:
  const std::string& t_;
  size_t at_ = 0;
  void Space() {
    while (at_ < t_.size() && (t_[at_] == ' ' || t_[at_] == '\t' || t_[at_] == '\r' || t_[at_] == '\n')) at_++;
  }
  bool Eat(char c) {
    Space();
    if (at_ < t_.size() && t_[at_] == c) return ++at_, true;
    return false;
  }
  bool Hex4(uint32_t& code) {
    if (at_ + 4 > t_.size()) return false;
    char* end = nullptr;
    const std::string hex = t_.substr(at_, 4);
    code = strtoul(hex.c_str(), &end, 16);
    at_ += 4;
    return end == hex.c_str() + 4;
  }
  static void Utf8(std::string& out, uint32_t c) {
    if (c < 0x80) {
      out += char(c);
    } else if (c < 0x800) {
      out += char(0xC0 | (c >> 6));
      out += char(0x80 | (c & 63));
    } else if (c < 0x10000) {
      out += char(0xE0 | (c >> 12));
      out += char(0x80 | ((c >> 6) & 63));
      out += char(0x80 | (c & 63));
    } else {
      out += char(0xF0 | (c >> 18));
      out += char(0x80 | ((c >> 12) & 63));
      out += char(0x80 | ((c >> 6) & 63));
      out += char(0x80 | (c & 63));
    }
  }
  bool String(std::string& out) {
    if (!Eat('"')) return false;
    while (at_ < t_.size()) {
      char c = t_[at_++];
      if (c == '"') return true;
      if (c != '\\') {
        out += c;
        continue;
      }
      if (at_ >= t_.size()) return false;
      c = t_[at_++];
      if (c == 'n') out += '\n';
      else if (c == 't') out += '\t';
      else if (c == 'r') out += '\r';
      else if (c == 'b') out += '\b';
      else if (c == 'f') out += '\f';
      else if (c == 'u') {
        uint32_t code, low;
        if (!Hex4(code)) return false;
        if (code >= 0xD800 && code < 0xDC00 && t_.compare(at_, 2, "\\u") == 0) {
          at_ += 2;
          if (!Hex4(low)) return false;
          code = 0x10000 + ((code - 0xD800) << 10) + (low - 0xDC00);
        }
        Utf8(out, code);
      } else {
        out += c;
      }
    }
    return false;
  }
  bool Read(Value& v, int depth) {
    if (depth > 16) return false;
    Space();
    if (at_ >= t_.size()) return false;
    const char c = t_[at_];
    if (c == '"') {
      v.type = Value::kString;
      return String(v.s);
    }
    if (c == '{') {
      at_++;
      v.type = Value::kObject;
      if (Eat('}')) return true;
      do {
        std::string key;
        if (!String(key) || !Eat(':') || !Read(v.o[key], depth + 1)) return false;
      } while (Eat(','));
      return Eat('}');
    }
    if (c == '[') {  // arrays (capability lists) are checked and skipped
      at_++;
      v.type = Value::kArray;
      if (Eat(']')) return true;
      do {
        Value item;
        if (!Read(item, depth + 1)) return false;
      } while (Eat(','));
      return Eat(']');
    }
    const size_t start = at_;
    while (at_ < t_.size() && std::string(",}] \t\r\n").find(t_[at_]) == std::string::npos) at_++;
    v.s = t_.substr(start, at_ - start);
    if (v.s == "true" || v.s == "false") v.type = Value::kBool;
    else if (v.s == "null") v.type = Value::kNull;
    else if (!v.s.empty() && (v.s[0] == '-' || (v.s[0] >= '0' && v.s[0] <= '9'))) v.type = Value::kNumber;
    else return false;
    return true;
  }
};

inline std::string Quote(const std::string& s) {
  std::string out = "\"";
  for (unsigned char c : s) {
    if (c == '"' || c == '\\') {
      out += '\\';
      out += char(c);
    } else if (c < 32) {
      char buf[8];
      snprintf(buf, sizeof(buf), "\\u%04x", c);
      out += buf;
    } else {
      out += char(c);
    }
  }
  return out + "\"";
}
}  // namespace json
