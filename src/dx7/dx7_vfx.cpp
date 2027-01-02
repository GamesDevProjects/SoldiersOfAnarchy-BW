#include "dx7/dx7_vfx.h"

#include "common/bw_logger.h"
#include "dx7/dx7_shaders.h"

#include <d3dcompiler.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <mutex>
#include <sstream>
#include <utility>

namespace bw::dx7 {

namespace {

constexpr float kVfxPi = 3.14159265358979323846f;
constexpr float kVfxTwoPi = 6.28318530717958647692f;
constexpr float kVfxDegToRad = kVfxPi / 180.0f;
constexpr uint32_t kVfxInitialVertexCapacity = 65536u;
constexpr uint32_t kVfxMaxJsonDepth = 32u;
constexpr uint32_t kVfxMaxJsonValues = 200000u;

template <typename T>
void SafeReleaseVfx(T*& ptr) noexcept {
    if (ptr) {
        ptr->Release();
        ptr = nullptr;
    }
}

bool FailVfx(std::string* outErr, const char* msg) {
    if (outErr) {
        *outErr = msg ? msg : "Unknown VFX error";
    }
    return false;
}

bool FailVfxStr(std::string* outErr, std::string msg) {
    if (outErr) {
        *outErr = std::move(msg);
    }
    return false;
}

bool IsSafeVfxIdentifier(std::string_view s) noexcept {
    if (s.empty() || s.size() > 128u) {
        return false;
    }
    if (s.find("..") != std::string_view::npos) {
        return false;
    }
    for (char ch : s) {
        const unsigned char c = static_cast<unsigned char>(ch);
        if (c < 0x20u || c == '/' || c == '\\' || c == ':' || c == '*' || c == '?' || c == '"') {
            return false;
        }
    }
    return true;
}

bool IsFiniteFloat(double v) noexcept {
    return std::isfinite(v) && std::fabs(v) <= 1.0e20;
}

// ---------------------------------------------------------------------------
// Minimal Bounded Clean-Room JSON Parser (Zero External Dependencies)
// ---------------------------------------------------------------------------

struct VfxJsonValue {
    enum class Type : uint8_t {
        Null = 0,
        Bool,
        Number,
        String,
        Array,
        Object,
    };

    Type type = Type::Null;
    bool boolVal = false;
    double numVal = 0.0;
    std::string strVal;
    std::vector<VfxJsonValue> arrVal;
    std::vector<std::pair<std::string, VfxJsonValue>> objVal;

    const VfxJsonValue* Find(const char* key) const noexcept {
        if (type != Type::Object || !key) {
            return nullptr;
        }
        for (const auto& kv : objVal) {
            if (kv.first == key) {
                return &kv.second;
            }
        }
        return nullptr;
    }
};

class VfxJsonParser final {
public:
    VfxJsonParser(const char* data, size_t size) noexcept
        : data_(data), size_(size), pos_(0u), valueCount_(0u) {}

    bool Parse(VfxJsonValue& outRoot, std::string& outErr) {
        if (size_ >= 3u &&
            static_cast<unsigned char>(data_[0]) == 0xEFu &&
            static_cast<unsigned char>(data_[1]) == 0xBBu &&
            static_cast<unsigned char>(data_[2]) == 0xBFu) {
            pos_ = 3u;
        }
        SkipWs();
        if (!ParseValue(outRoot, 0u, outErr)) {
            return false;
        }
        SkipWs();
        if (pos_ != size_) {
            outErr = "JSON: trailing non-whitespace characters";
            return false;
        }
        return true;
    }

private:
    void SkipWs() noexcept {
        while (pos_ < size_) {
            const char c = data_[pos_];
            if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
                ++pos_;
            } else {
                break;
            }
        }
    }

    static bool ParseHex4(const char* p, uint32_t& outVal) noexcept {
        uint32_t v = 0u;
        for (int i = 0; i < 4; ++i) {
            const char c = p[i];
            uint32_t d = 0u;
            if (c >= '0' && c <= '9') d = static_cast<uint32_t>(c - '0');
            else if (c >= 'a' && c <= 'f') d = static_cast<uint32_t>(c - 'a' + 10);
            else if (c >= 'A' && c <= 'F') d = static_cast<uint32_t>(c - 'A' + 10);
            else return false;
            v = (v << 4u) | d;
        }
        outVal = v;
        return true;
    }

    static void AppendUtf8(std::string& dst, uint32_t cp) {
        if (cp <= 0x7Fu) {
            dst.push_back(static_cast<char>(cp));
        } else if (cp <= 0x7FFu) {
            dst.push_back(static_cast<char>(0xC0u | (cp >> 6u)));
            dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0xFFFFu) {
            dst.push_back(static_cast<char>(0xE0u | (cp >> 12u)));
            dst.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
            dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        } else if (cp <= 0x10FFFFu) {
            dst.push_back(static_cast<char>(0xF0u | (cp >> 18u)));
            dst.push_back(static_cast<char>(0x80u | ((cp >> 12u) & 0x3Fu)));
            dst.push_back(static_cast<char>(0x80u | ((cp >> 6u) & 0x3Fu)));
            dst.push_back(static_cast<char>(0x80u | (cp & 0x3Fu)));
        }
    }

    bool ParseString(std::string& out, std::string& outErr) {
        if (pos_ >= size_ || data_[pos_] != '"') {
            outErr = "JSON: expected opening quote";
            return false;
        }
        ++pos_;
        out.clear();
        while (pos_ < size_) {
            const char c = data_[pos_++];
            if (c == '"') {
                return true;
            }
            if (static_cast<unsigned char>(c) < 0x20u) {
                outErr = "JSON: unescaped control character in string";
                return false;
            }
            if (c == '\\') {
                if (pos_ >= size_) {
                    outErr = "JSON: truncated string escape";
                    return false;
                }
                const char esc = data_[pos_++];
                switch (esc) {
                    case '"':  out.push_back('"');  break;
                    case '\\': out.push_back('\\'); break;
                    case '/':  out.push_back('/');  break;
                    case 'b':  out.push_back('\b'); break;
                    case 'f':  out.push_back('\f'); break;
                    case 'n':  out.push_back('\n'); break;
                    case 'r':  out.push_back('\r'); break;
                    case 't':  out.push_back('\t'); break;
                    case 'u': {
                        if (size_ - pos_ < 4u) {
                            outErr = "JSON: truncated unicode escape";
                            return false;
                        }
                        uint32_t cp = 0u;
                        if (!ParseHex4(data_ + pos_, cp)) {
                            outErr = "JSON: invalid unicode hex escape";
                            return false;
                        }
                        pos_ += 4u;
                        if (cp >= 0xD800u && cp <= 0xDBFFu) {
                            if (size_ - pos_ < 6u || data_[pos_] != '\\' || data_[pos_ + 1u] != 'u') {
                                outErr = "JSON: missing low surrogate";
                                return false;
                            }
                            uint32_t low = 0u;
                            if (!ParseHex4(data_ + pos_ + 2u, low) || low < 0xDC00u || low > 0xDFFFu) {
                                outErr = "JSON: invalid low surrogate";
                                return false;
                            }
                            pos_ += 6u;
                            cp = 0x10000u + (((cp - 0xD800u) << 10u) | (low - 0xDC00u));
                        } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                            outErr = "JSON: lone low surrogate";
                            return false;
                        }
                        AppendUtf8(out, cp);
                        break;
                    }
                    default:
                        outErr = "JSON: unknown escape sequence";
                        return false;
                }
            } else {
                out.push_back(c);
            }
        }
        outErr = "JSON: unterminated string";
        return false;
    }

    bool ParseNumber(double& outNum, std::string& outErr) {
        const size_t start = pos_;
        if (pos_ < size_ && data_[pos_] == '-') {
            ++pos_;
        }
        if (pos_ >= size_) {
            outErr = "JSON: truncated number";
            return false;
        }
        if (data_[pos_] == '0') {
            ++pos_;
        } else if (data_[pos_] >= '1' && data_[pos_] <= '9') {
            while (pos_ < size_ && data_[pos_] >= '0' && data_[pos_] <= '9') {
                ++pos_;
            }
        } else {
            outErr = "JSON: invalid number";
            return false;
        }
        if (pos_ < size_ && data_[pos_] == '.') {
            ++pos_;
            if (pos_ >= size_ || data_[pos_] < '0' || data_[pos_] > '9') {
                outErr = "JSON: invalid fractional part";
                return false;
            }
            while (pos_ < size_ && data_[pos_] >= '0' && data_[pos_] <= '9') {
                ++pos_;
            }
        }
        if (pos_ < size_ && (data_[pos_] == 'e' || data_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < size_ && (data_[pos_] == '+' || data_[pos_] == '-')) {
                ++pos_;
            }
            if (pos_ >= size_ || data_[pos_] < '0' || data_[pos_] > '9') {
                outErr = "JSON: invalid exponent";
                return false;
            }
            while (pos_ < size_ && data_[pos_] >= '0' && data_[pos_] <= '9') {
                ++pos_;
            }
        }
        std::string token(data_ + start, pos_ - start);
        char* endPtr = nullptr;
        const double val = std::strtod(token.c_str(), &endPtr);
        if (endPtr != token.c_str() + token.size() || !std::isfinite(val)) {
            outErr = "JSON: non-finite number";
            return false;
        }
        outNum = val;
        return true;
    }

    bool ParseValue(VfxJsonValue& out, uint32_t depth, std::string& outErr) {
        if (depth > kVfxMaxJsonDepth) {
            outErr = "JSON: max nesting depth exceeded";
            return false;
        }
        if (++valueCount_ > kVfxMaxJsonValues) {
            outErr = "JSON: max value count exceeded";
            return false;
        }
        SkipWs();
        if (pos_ >= size_) {
            outErr = "JSON: unexpected EOF";
            return false;
        }
        const char c = data_[pos_];
        if (c == '{') {
            ++pos_;
            out.type = VfxJsonValue::Type::Object;
            out.objVal.clear();
            SkipWs();
            if (pos_ < size_ && data_[pos_] == '}') {
                ++pos_;
                return true;
            }
            while (true) {
                SkipWs();
                std::string key;
                if (!ParseString(key, outErr)) {
                    return false;
                }
                SkipWs();
                if (pos_ >= size_ || data_[pos_] != ':') {
                    outErr = "JSON: expected ':' in object";
                    return false;
                }
                ++pos_;
                VfxJsonValue val;
                if (!ParseValue(val, depth + 1u, outErr)) {
                    return false;
                }
                out.objVal.emplace_back(std::move(key), std::move(val));
                SkipWs();
                if (pos_ >= size_) {
                    outErr = "JSON: unterminated object";
                    return false;
                }
                if (data_[pos_] == ',') {
                    ++pos_;
                    continue;
                }
                if (data_[pos_] == '}') {
                    ++pos_;
                    return true;
                }
                outErr = "JSON: expected ',' or '}' in object";
                return false;
            }
        }
        if (c == '[') {
            ++pos_;
            out.type = VfxJsonValue::Type::Array;
            out.arrVal.clear();
            SkipWs();
            if (pos_ < size_ && data_[pos_] == ']') {
                ++pos_;
                return true;
            }
            while (true) {
                VfxJsonValue elem;
                if (!ParseValue(elem, depth + 1u, outErr)) {
                    return false;
                }
                out.arrVal.push_back(std::move(elem));
                SkipWs();
                if (pos_ >= size_) {
                    outErr = "JSON: unterminated array";
                    return false;
                }
                if (data_[pos_] == ',') {
                    ++pos_;
                    continue;
                }
                if (data_[pos_] == ']') {
                    ++pos_;
                    return true;
                }
                outErr = "JSON: expected ',' or ']' in array";
                return false;
            }
        }
        if (c == '"') {
            out.type = VfxJsonValue::Type::String;
            return ParseString(out.strVal, outErr);
        }
        if (c == 't' && size_ - pos_ >= 4u && std::memcmp(data_ + pos_, "true", 4u) == 0) {
            pos_ += 4u;
            out.type = VfxJsonValue::Type::Bool;
            out.boolVal = true;
            return true;
        }
        if (c == 'f' && size_ - pos_ >= 5u && std::memcmp(data_ + pos_, "false", 5u) == 0) {
            pos_ += 5u;
            out.type = VfxJsonValue::Type::Bool;
            out.boolVal = false;
            return true;
        }
        if (c == 'n' && size_ - pos_ >= 4u && std::memcmp(data_ + pos_, "null", 4u) == 0) {
            pos_ += 4u;
            out.type = VfxJsonValue::Type::Null;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            out.type = VfxJsonValue::Type::Number;
            return ParseNumber(out.numVal, outErr);
        }
        outErr = "JSON: unexpected token";
        return false;
    }

    const char* data_ = nullptr;
    size_t size_ = 0u;
    size_t pos_ = 0u;
    uint32_t valueCount_ = 0u;
};

// ---------------------------------------------------------------------------
// Schema Parsing Helpers
// ---------------------------------------------------------------------------

bool ReadOptFloat(
    const VfxJsonValue& obj,
    const char* key,
    float& outVal,
    float minAllowed,
    float maxAllowed,
    std::string* outErr
) {
    const VfxJsonValue* v = obj.Find(key);
    if (!v) {
        return true;
    }
    if (v->type != VfxJsonValue::Type::Number || !IsFiniteFloat(v->numVal)) {
        return FailVfxStr(outErr, std::string("Field '") + key + "' must be a finite number");
    }
    const float f = static_cast<float>(v->numVal);
    if (!std::isfinite(f) || f < minAllowed || f > maxAllowed) {
        return FailVfxStr(outErr, std::string("Field '") + key + "' out of valid range");
    }
    outVal = f;
    return true;
}

bool ReadOptBool(
    const VfxJsonValue& obj,
    const char* key,
    bool& outVal,
    std::string* outErr
) {
    const VfxJsonValue* v = obj.Find(key);
    if (!v) {
        return true;
    }
    if (v->type != VfxJsonValue::Type::Bool) {
        return FailVfxStr(outErr, std::string("Field '") + key + "' must be a boolean");
    }
    outVal = v->boolVal;
    return true;
}

bool ReadOptRange(
    const VfxJsonValue& obj,
    const char* key,
    VfxRange& outRange,
    float minAllowed,
    float maxAllowed,
    bool* outPresent,
    std::string* outErr
) {
    const VfxJsonValue* v = obj.Find(key);
    if (!v) {
        if (outPresent) *outPresent = false;
        return true;
    }
    if (outPresent) *outPresent = true;
    if (v->type == VfxJsonValue::Type::Number) {
        if (!IsFiniteFloat(v->numVal)) {
            return FailVfxStr(outErr, std::string("Range '") + key + "' must be finite");
        }
        const float f = static_cast<float>(v->numVal);
        if (!std::isfinite(f) || f < minAllowed || f > maxAllowed) {
            return FailVfxStr(outErr, std::string("Range '") + key + "' out of bounds");
        }
        outRange.minVal = f;
        outRange.maxVal = f;
        return true;
    }
    if (v->type == VfxJsonValue::Type::Array && v->arrVal.size() == 2u) {
        const auto& a0 = v->arrVal[0];
        const auto& a1 = v->arrVal[1];
        if (a0.type != VfxJsonValue::Type::Number || a1.type != VfxJsonValue::Type::Number ||
            !IsFiniteFloat(a0.numVal) || !IsFiniteFloat(a1.numVal)) {
            return FailVfxStr(outErr, std::string("Range '") + key + "' elements must be finite numbers");
        }
        const float lo = static_cast<float>(a0.numVal);
        const float hi = static_cast<float>(a1.numVal);
        if (!std::isfinite(lo) || !std::isfinite(hi) ||
            lo < minAllowed || hi > maxAllowed || lo > hi) {
            return FailVfxStr(outErr, std::string("Range '") + key + "' invalid bounds");
        }
        outRange.minVal = lo;
        outRange.maxVal = hi;
        return true;
    }
    return FailVfxStr(outErr, std::string("Range '") + key + "' must be a number or [min, max]");
}

bool ParseScalarCurve(
    const VfxJsonValue& curvesObj,
    const char* key,
    VfxScalarCurve& outCurve,
    std::string* outErr
) {
    const VfxJsonValue* v = curvesObj.Find(key);
    if (!v) {
        outCurve.count = 0u;
        return true;
    }
    if (v->type != VfxJsonValue::Type::Array || v->arrVal.empty() || v->arrVal.size() > kVfxMaxCurveKeys) {
        return FailVfxStr(outErr, std::string("Curve '") + key + "' must have 1..8 keys");
    }
    float prevT = -1.0f;
    outCurve.count = static_cast<uint32_t>(v->arrVal.size());
    for (size_t i = 0u; i < v->arrVal.size(); ++i) {
        const auto& pair = v->arrVal[i];
        if (pair.type != VfxJsonValue::Type::Array || pair.arrVal.size() != 2u ||
            pair.arrVal[0].type != VfxJsonValue::Type::Number ||
            pair.arrVal[1].type != VfxJsonValue::Type::Number ||
            !IsFiniteFloat(pair.arrVal[0].numVal) ||
            !IsFiniteFloat(pair.arrVal[1].numVal)) {
            return FailVfxStr(outErr, std::string("Curve '") + key + "' has malformed key");
        }
        const float kt = static_cast<float>(pair.arrVal[0].numVal);
        const float kv = static_cast<float>(pair.arrVal[1].numVal);
        if (kt < 0.0f || kt > 1.0f || kt < prevT) {
            return FailVfxStr(outErr, std::string("Curve '") + key + "' keys must be monotonic in [0, 1]");
        }
        outCurve.t[i] = kt;
        outCurve.v[i] = kv;
        prevT = kt;
    }
    return true;
}

bool ParseVec3Curve(
    const VfxJsonValue& curvesObj,
    const char* key,
    VfxVec3Curve& outCurve,
    std::string* outErr
) {
    const VfxJsonValue* v = curvesObj.Find(key);
    if (!v) {
        outCurve.count = 0u;
        return true;
    }
    if (v->type != VfxJsonValue::Type::Array || v->arrVal.empty() || v->arrVal.size() > kVfxMaxCurveKeys) {
        return FailVfxStr(outErr, std::string("Curve '") + key + "' must have 1..8 keys");
    }
    float prevT = -1.0f;
    outCurve.count = static_cast<uint32_t>(v->arrVal.size());
    for (size_t i = 0u; i < v->arrVal.size(); ++i) {
        const auto& pair = v->arrVal[i];
        if (pair.type != VfxJsonValue::Type::Array || pair.arrVal.size() != 2u ||
            pair.arrVal[0].type != VfxJsonValue::Type::Number ||
            pair.arrVal[1].type != VfxJsonValue::Type::Array ||
            pair.arrVal[1].arrVal.size() != 3u ||
            !IsFiniteFloat(pair.arrVal[0].numVal)) {
            return FailVfxStr(outErr, std::string("Curve '") + key + "' has malformed vec3 key");
        }
        const float kt = static_cast<float>(pair.arrVal[0].numVal);
        if (kt < 0.0f || kt > 1.0f || kt < prevT) {
            return FailVfxStr(outErr, std::string("Curve '") + key + "' keys must be monotonic in [0, 1]");
        }
        outCurve.t[i] = kt;
        for (int c = 0; c < 3; ++c) {
            const auto& cv = pair.arrVal[1].arrVal[static_cast<size_t>(c)];
            if (cv.type != VfxJsonValue::Type::Number || !IsFiniteFloat(cv.numVal)) {
                return FailVfxStr(outErr, std::string("Curve '") + key + "' color component must be finite");
            }
            outCurve.v[i][c] = static_cast<float>(cv.numVal);
        }
        prevT = kt;
    }
    return true;
}

bool ParseLayerTypeEnum(std::string_view s, VfxLayerType& outType) noexcept {
    if (s == "billboard")       { outType = VfxLayerType::Billboard; return true; }
    if (s == "spark_streak")    { outType = VfxLayerType::SparkStreak; return true; }
    if (s == "ground_ring")     { outType = VfxLayerType::GroundRing; return true; }
    if (s == "ribbon")          { outType = VfxLayerType::Ribbon; return true; }
    if (s == "distortion_ring") { outType = VfxLayerType::DistortionRing; return true; }
    if (s == "dynamic_light")   { outType = VfxLayerType::DynamicLight; return true; }
    return false;
}

bool ParseBlendModeEnum(std::string_view s, VfxBlendMode& outBlend) noexcept {
    if (s == "alpha")        { outBlend = VfxBlendMode::Alpha; return true; }
    if (s == "premul_alpha") { outBlend = VfxBlendMode::PremulAlpha; return true; }
    if (s == "additive")     { outBlend = VfxBlendMode::Additive; return true; }
    if (s == "distortion")   { outBlend = VfxBlendMode::Distortion; return true; }
    return false;
}

bool ParseSpawnShapeEnum(std::string_view s, VfxSpawnShape& outShape) noexcept {
    if (s == "point")      { outShape = VfxSpawnShape::Point; return true; }
    if (s == "sphere")     { outShape = VfxSpawnShape::Sphere; return true; }
    if (s == "hemisphere") { outShape = VfxSpawnShape::Hemisphere; return true; }
    if (s == "cone")       { outShape = VfxSpawnShape::Cone; return true; }
    if (s == "disk")       { outShape = VfxSpawnShape::Disk; return true; }
    if (s == "ring")       { outShape = VfxSpawnShape::Ring; return true; }
    return false;
}

bool ReadOptVec3(
    const VfxJsonValue& obj,
    const char* key,
    float outVec[3],
    float minAllowed,
    float maxAllowed,
    std::string* outErr
) {
    const VfxJsonValue* v = obj.Find(key);
    if (!v) {
        return true;
    }
    if (v->type != VfxJsonValue::Type::Array || v->arrVal.size() != 3u) {
        return FailVfxStr(outErr, std::string("Field '") + key + "' must be a 3-element array");
    }
    for (int i = 0; i < 3; ++i) {
        const auto& elem = v->arrVal[static_cast<size_t>(i)];
        if (elem.type != VfxJsonValue::Type::Number || !IsFiniteFloat(elem.numVal)) {
            return FailVfxStr(outErr, std::string("Field '") + key + "' elements must be finite numbers");
        }
        const float f = static_cast<float>(elem.numVal);
        if (!std::isfinite(f) || f < minAllowed || f > maxAllowed) {
            return FailVfxStr(outErr, std::string("Field '") + key + "' element out of bounds");
        }
        outVec[i] = f;
    }
    return true;
}

bool ReadOptUint(
    const VfxJsonValue& obj,
    const char* key,
    uint32_t& outVal,
    uint32_t minAllowed,
    uint32_t maxAllowed,
    std::string* outErr
) {
    const VfxJsonValue* v = obj.Find(key);
    if (!v) {
        return true;
    }
    if (v->type != VfxJsonValue::Type::Number || !IsFiniteFloat(v->numVal)) {
        return FailVfxStr(outErr, std::string("Field '") + key + "' must be a finite number");
    }
    const long long iv = std::llround(v->numVal);
    if (iv < static_cast<long long>(minAllowed) || iv > static_cast<long long>(maxAllowed)) {
        return FailVfxStr(outErr, std::string("Field '") + key + "' out of bounds");
    }
    outVal = static_cast<uint32_t>(iv);
    return true;
}

bool ReadOptSafeId(
    const VfxJsonValue& obj,
    const char* key,
    std::string& outVal,
    std::string* outErr
) {
    const VfxJsonValue* v = obj.Find(key);
    if (!v) {
        return true;
    }
    if (v->type != VfxJsonValue::Type::String || !IsSafeVfxIdentifier(v->strVal)) {
        return FailVfxStr(outErr, std::string("Field '") + key + "' must be a valid identifier");
    }
    outVal = v->strVal;
    return true;
}

float PosMod(float v, float m) noexcept {
    const float r = std::fmod(v, m);
    return (r < 0.0f) ? (r + m) : r;
}

float Smooth01(float edge0, float edge1, float x) noexcept {
    const float t = std::clamp((x - edge0) / std::max(1.0e-5f, edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

float CellHash01(int32_t ix, int32_t iy, int32_t salt) noexcept {
    uint32_t h =
        (static_cast<uint32_t>(ix) * 374761393u) ^
        (static_cast<uint32_t>(iy) * 668265263u) ^
        (static_cast<uint32_t>(salt) * 1442695041u);
    h = (h ^ (h >> 13u)) * 1274126177u;
    h = h ^ (h >> 16u);
    return static_cast<float>(h) * (1.0f / 4294967296.0f);
}

void Vec3Normalize(const float in[3], float out[3]) noexcept {
    const float lenSq = in[0] * in[0] + in[1] * in[1] + in[2] * in[2];
    if (lenSq <= 1.0e-12f || !std::isfinite(lenSq)) {
        out[0] = 0.0f;
        out[1] = 0.0f;
        out[2] = 1.0f;
        return;
    }
    const float invLen = 1.0f / std::sqrt(lenSq);
    out[0] = in[0] * invLen;
    out[1] = in[1] * invLen;
    out[2] = in[2] * invLen;
}

void Vec3Cross(const float a[3], const float b[3], float out[3]) noexcept {
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

void SampleSpawnDirection(
    VfxSpawnShape shape,
    float coneAngleDeg,
    const float fwd[3],
    VfxSplitMix32& rng,
    float outDir[3]
) noexcept {
    const float coneRad = std::clamp(coneAngleDeg, 0.0f, 180.0f) * kVfxDegToRad;
    if (shape == VfxSpawnShape::Point || shape == VfxSpawnShape::Sphere) {
        const float z = rng.NextFloat01() * 2.0f - 1.0f;
        const float phi = rng.NextFloat01() * kVfxTwoPi;
        const float r = std::sqrt(std::max(0.0f, 1.0f - z * z));
        outDir[0] = r * std::cos(phi);
        outDir[1] = r * std::sin(phi);
        outDir[2] = z;
        return;
    }
    if (shape == VfxSpawnShape::Hemisphere) {
        const float cosMin = std::cos(std::min(coneRad, kVfxPi * 0.495f));
        const float z = cosMin + rng.NextFloat01() * (1.0f - cosMin);
        const float phi = rng.NextFloat01() * kVfxTwoPi;
        const float r = std::sqrt(std::max(0.0f, 1.0f - z * z));
        outDir[0] = r * std::cos(phi);
        outDir[1] = r * std::sin(phi);
        outDir[2] = z;
        return;
    }
    // Cone / disk / ring aligned to fwd (default +Z)
    float f[3]{};
    Vec3Normalize(fwd, f);
    const float upRef[3] = {
        (std::fabs(f[2]) < 0.92f) ? 0.0f : 1.0f,
        0.0f,
        (std::fabs(f[2]) < 0.92f) ? 1.0f : 0.0f,
    };
    float rightRaw[3]{};
    Vec3Cross(f, upRef, rightRaw);
    float right[3]{};
    Vec3Normalize(rightRaw, right);
    float up[3]{};
    Vec3Cross(right, f, up);

    const float cosMax = std::cos(coneRad);
    const float cosA = cosMax + rng.NextFloat01() * (1.0f - cosMax);
    const float sinA = std::sqrt(std::max(0.0f, 1.0f - cosA * cosA));
    const float phi = rng.NextFloat01() * kVfxTwoPi;
    const float cp = std::cos(phi);
    const float sp = std::sin(phi);
    outDir[0] = f[0] * cosA + (right[0] * cp + up[0] * sp) * sinA;
    outDir[1] = f[1] * cosA + (right[1] * cp + up[1] * sp) * sinA;
    outDir[2] = f[2] * cosA + (right[2] * cp + up[2] * sp) * sinA;
}

void UnpackRgb24(uint32_t colorRgb, float out[3]) noexcept {
    out[0] = static_cast<float>((colorRgb >> 16u) & 0xFFu) / 255.0f;
    out[1] = static_cast<float>((colorRgb >> 8u) & 0xFFu) / 255.0f;
    out[2] = static_cast<float>(colorRgb & 0xFFu) / 255.0f;
}

// ---------------------------------------------------------------------------
// HLSL Constant Buffer Layouts (16-byte aligned, SM 4.0 / FL 10_0 safe)
// ---------------------------------------------------------------------------

struct alignas(16) VfxFrameCb {
    D3DMATRIX viewProj;          // 64
    float camPosInvW[4];         // 16: xyz = camPos, w = invRtW
    float camRightInvH[4];       // 16: xyz = camRight, w = invRtH
    float camUp[4];              // 16: xyz = camUp, w = 0
    float camFwd[4];             // 16: xyz = camFwd, w = 0
    float sunDir[4];             // 16: xyz = sunDir, w = 0
    float sunDiffuse[4];         // 16: rgb = sunDiffuse, w = 0
    float sunAmbient[4];         // 16: rgb = sunAmbient, w = 0
    float depthProjParams[4];    // 16: x = P._33, y = P._43, z = P._34, w = P._44
    float depthSignAndFlags[4];  // 16: x = forwardZSign, y = enableSoft, z = enableDynLights, w = 0
};
static_assert(sizeof(VfxFrameCb) == 208, "VfxFrameCb must be 208 bytes");
static_assert(sizeof(VfxFrameCb) % 16 == 0, "VfxFrameCb must be 16-byte aligned");

struct alignas(16) VfxDrawCb {
    float gridAndBoost[4];       // 16: x = gridCols, y = gridRows, z = emissiveBoost, w = distortionStrength
    float lightingWeights[4];    // 16: x = sunWeight, y = ambientWeight, z = dynLightWeight, w = transmissionWeight
    float softAndMisc[4];        // 16: x = softFadeDist, y = isHorizontalGroundRing (0/1), z = 0, w = 0
    uint32_t drawFlags[4];       // 16: x = frameCrossfade, y = blendMode (0/1/2), z = hasLightmap, w = litSmoke
};
static_assert(sizeof(VfxDrawCb) == 64, "VfxDrawCb must be 64 bytes");
static_assert(sizeof(VfxDrawCb) % 16 == 0, "VfxDrawCb must be 16-byte aligned");

struct alignas(16) VfxPostCb {
    float halfPixelBloom[4];     // 16: x = 0.5/srcW, y = 0.5/srcH, z = bloomStrength, w = enableBloom (0/1)
    float vpUvRect[4];           // 16: x = vpX/rtW, y = vpY/rtH, z = vpW/rtW, w = vpH/rtH
    float vpUvBounds[4];         // 16: x = minU, y = minV, z = maxU, w = maxV
};
static_assert(sizeof(VfxPostCb) == 48, "VfxPostCb must be 48 bytes");
static_assert(sizeof(VfxPostCb) % 16 == 0, "VfxPostCb must be 16-byte aligned");

// ---------------------------------------------------------------------------
// HLSL SM 4.0 Shaders (Exact vfx_schema_v1 & tools/vfx_viewer Parity, FL 10_0 Safe)
// ---------------------------------------------------------------------------

constexpr const char kVfxHlslSource[] = R"HLSL(
cbuffer VfxFrameCB : register(b0) {
    row_major float4x4 gViewProj;
    float4 gCamPosInvW;
    float4 gCamRightInvH;
    float4 gCamUp;
    float4 gCamFwd;
    float4 gSunDir;
    float4 gSunDiffuse;
    float4 gSunAmbient;
    float4 gDepthProjParams;
    float4 gDepthSignAndFlags;
};

cbuffer VfxDrawCB : register(b1) {
    float4 gGridAndBoost;
    float4 gLightingWeights;
    float4 gSoftAndMisc;
    uint4 gDrawFlags;
};

cbuffer DynamicLightsCB : register(b3) {
    float4 gDynPosRadius[32];
    float4 gDynDirConeCos[32];
    float4 gDynColorIntensity[32];
    float4 gDynLightParams;
    uint4 gDynLightInfo;
};

Texture2D gAlbedoTex   : register(t0);
Texture2D gLightmapTex : register(t1);
Texture2D gDepthTex    : register(t2);

SamplerState gAlbedoSampler : register(s0);
SamplerState gPointSampler  : register(s1);

struct VfxVSIn {
    float3 pos    : POSITION0;
    float2 uv     : TEXCOORD0;
    float4 color  : COLOR0;
    float4 params : TEXCOORD1;
};

struct VfxPSIn {
    float4 pos      : SV_Position;
    float2 uv       : TEXCOORD0;
    float4 color    : COLOR0;
    float4 params   : TEXCOORD1;
    float3 worldPos : TEXCOORD2;
};

struct VfxPSOut {
    float4 color    : SV_Target0;
    float4 emissive : SV_Target1;
};

VfxPSIn VfxVSMain(VfxVSIn input) {
    VfxPSIn o;
    o.pos = mul(float4(input.pos, 1.0), gViewProj);
    o.uv = input.uv;
    o.color = input.color;
    o.params = input.params;
    o.worldPos = input.pos;
    return o;
}

float2 FlipbookUv(float2 uv, float frameIdx, float2 grid) {
    float cols = max(grid.x, 1.0);
    float rows = max(grid.y, 1.0);
    float total = cols * rows;
    if (total <= 1.5) {
        return uv;
    }
    float idx = fmod(max(frameIdx, 0.0), total);
    float col = fmod(floor(idx), cols);
    float row = floor(idx / cols);
    float2 insetUv = clamp(uv, 0.004, 0.996);
    return float2((col + insetUv.x) / cols, (row + insetUv.y) / rows);
}

// 5-stop Blackbody Fire Ramp matching docs/vfx_schema_v1.md Section 6.3
float3 BlackbodyRamp(float h) {
    h = saturate(h);
    float3 c0 = float3(0.00, 0.00, 0.00);
    float3 c1 = float3(0.55, 0.06, 0.01);
    float3 c2 = float3(1.00, 0.28, 0.03);
    float3 c3 = float3(1.00, 0.72, 0.22);
    float3 c4 = float3(1.00, 0.98, 0.88);
    if (h < 0.25) return lerp(c0, c1, h / 0.25);
    if (h < 0.50) return lerp(c1, c2, (h - 0.25) / 0.25);
    if (h < 0.78) return lerp(c2, c3, (h - 0.50) / 0.28);
    return lerp(c3, c4, (h - 0.78) / 0.22);
}

// DirectX 11 [0, 1] NDC depth -> linear view-space depth (NOT OpenGL z*2-1).
float LinearizeDepthD3D11(float ndcZ01) {
    float denom = ndcZ01 * gDepthProjParams.z - gDepthProjParams.x;
    float safeDenom = (abs(denom) < 1.0e-6) ? ((denom < 0.0) ? -1.0e-6 : 1.0e-6) : denom;
    float zView = (gDepthProjParams.y - ndcZ01 * gDepthProjParams.w) / safeDenom;
    return zView * gDepthSignAndFlags.x;
}

VfxPSOut VfxPSMain(VfxPSIn input) {
    float frameFloat = input.params.x;
    float f0 = floor(frameFloat);
    float f1 = f0 + 1.0;
    float fracVal = frac(frameFloat);

    float2 grid = gGridAndBoost.xy;
    uint hasLightmap = gDrawFlags.z;
    float2 uv0 = FlipbookUv(input.uv, f0, grid);
    float4 texA = gAlbedoTex.Sample(gAlbedoSampler, uv0);
    float4 lmA = (hasLightmap != 0u) ? gLightmapTex.Sample(gAlbedoSampler, uv0) : float4(0.5, 0.5, 1.0, 0.0);

    if (gDrawFlags.x != 0u && (grid.x * grid.y) > 1.5) {
        float2 uv1 = FlipbookUv(input.uv, f1, grid);
        float4 texB = gAlbedoTex.Sample(gAlbedoSampler, uv1);
        float4 lmB = (hasLightmap != 0u) ? gLightmapTex.Sample(gAlbedoSampler, uv1) : float4(0.5, 0.5, 1.0, 0.0);
        texA = lerp(texA, texB, fracVal);
        lmA = lerp(lmA, lmB, fracVal);
    }

    float alpha = texA.a * input.color.a;

    // Soft particle depth fade using D3D11 [0, 1] NDC depth + smoothstep S-curve
    float softFadeDist = gSoftAndMisc.x;
    if (gDepthSignAndFlags.y > 0.5 && softFadeDist > 0.001) {
        float2 screenUv = input.pos.xy * float2(gCamPosInvW.w, gCamRightInvH.w);
        float sceneDepth01 = gDepthTex.SampleLevel(gPointSampler, screenUv, 0.0).r;
        float dScene = LinearizeDepthD3D11(sceneDepth01);
        float dPart = LinearizeDepthD3D11(input.pos.z);
        float depthDiff = dScene - dPart;
        float softFade = saturate(depthDiff / max(softFadeDist, 0.001));
        softFade = softFade * softFade * (3.0 - 2.0 * softFade);
        alpha *= softFade;
    }

    uint blendMode = gDrawFlags.y;
    if (alpha < 0.002 && blendMode != 2u) {
        discard;
    }

    float3 baseCol = texA.rgb * input.color.rgb;
    float3 litCol = baseCol;

    // 6-point directional lit smoke + lm.b AO + forward-scattering backscatter + 32 DynamicLightsCB
    if (gDrawFlags.w != 0u) {
        float2 nxy = lmA.rg * 2.0 - 1.0;
        float ca = cos(input.params.w);
        float sa = sin(input.params.w);
        float2 rxy = float2(nxy.x * ca - nxy.y * sa, nxy.x * sa + nxy.y * ca);
        float3 N_local = normalize(float3(rxy, max(0.18, lmA.b)));
        float3 N_world;
        if (gSoftAndMisc.y > 0.5) {
            // Horizontal ground_ring lies in the world XY plane with geometric normal +Z = (0, 0, 1).
            N_world = N_local;
        } else {
            N_world = normalize(
                gCamRightInvH.xyz * N_local.x +
                gCamUp.xyz * N_local.y -
                gCamFwd.xyz * N_local.z
            );
        }
        float3 V_world = normalize(gCamPosInvW.xyz - input.worldPos);

        float NdotL = dot(N_world, -gSunDir.xyz);
        float wrapDiff = saturate((NdotL + 0.30) / 1.30) * (0.45 + 0.55 * lmA.b);
        float backScatter = pow(saturate(dot(V_world, gSunDir.xyz)), 3.0) *
                            gLightingWeights.w * (1.0 - alpha * 0.6);
        float3 lighting = gSunAmbient.rgb * gLightingWeights.y +
                          gSunDiffuse.rgb * (wrapDiff * gLightingWeights.x + backScatter);

        if (gDepthSignAndFlags.z > 0.5 && (gDynLightInfo.y & 1u) != 0u && gDynLightInfo.x > 0u) {
            uint lightCount = min(gDynLightInfo.x, 32u);
            [loop]
            for (uint i = 0u; i < lightCount; ++i) {
                float3 toL = gDynPosRadius[i].xyz - input.worldPos;
                float dist = length(toL);
                float rad = max(gDynPosRadius[i].w, 0.01);
                if (dist < rad) {
                    float3 Ldir = toL / max(dist, 0.001);
                    float att = 1.0 - dist / rad;
                    att = att * att;
                    float spotFactor = 1.0;
                    if (gDynDirConeCos[i].w > -1.5) {
                        float cosTheta = dot(-Ldir, gDynDirConeCos[i].xyz);
                        spotFactor = saturate((cosTheta - gDynDirConeCos[i].w) / max(1.0 - gDynDirConeCos[i].w, 0.05));
                    }
                    float wrapL = dot(N_world, Ldir) * 0.5 + 0.5;
                    lighting += gDynColorIntensity[i].rgb *
                                (gDynColorIntensity[i].w * gDynLightParams.x * att * spotFactor * wrapL * gLightingWeights.z);
                }
            }
        }
        litCol = baseCol * lighting;
    }

    // 5-stop Blackbody fire ramp & emissive HDR
    float bbTemp = input.params.y;
    float emScale = input.params.z;
    float emissiveBoost = gGridAndBoost.z;
    float3 emissive = float3(0.0, 0.0, 0.0);
    float heatMask = 0.0;
    if (hasLightmap != 0u && bbTemp > 0.001) {
        float h = saturate(lmA.a * bbTemp);
        heatMask = saturate(h * 1.45);
        emissive = BlackbodyRamp(h) * emissiveBoost * emScale;
        emissive *= smoothstep(0.04, 0.32, alpha);
    } else if (emissiveBoost > 0.001 && emScale > 0.001) {
        emissive = baseCol * emissiveBoost * emScale;
    }

    static const float kBloomThreshold = 0.85;
    VfxPSOut o;
    if (blendMode == 1u) {
        // premul_alpha: ONE, INV_SRC_ALPHA with soot cavity darkening
        float3 sootLit = litCol * (1.0 - 0.78 * heatMask);
        float3 rgb = sootLit * alpha + emissive;
        o.color = float4(rgb, alpha);
        o.emissive = float4(max(emissive - kBloomThreshold, 0.0), alpha);
    } else if (blendMode == 2u) {
        // additive: SRC_ALPHA, ONE
        float3 rgb = (emissiveBoost > 0.001) ? emissive : litCol;
        o.color = float4(rgb, alpha);
        o.emissive = float4(max(rgb - kBloomThreshold, 0.0), alpha);
    } else {
        // alpha: SRC_ALPHA, INV_SRC_ALPHA
        float3 rgb = litCol + emissive;
        o.color = float4(rgb, alpha);
        o.emissive = float4(max(emissive - kBloomThreshold, 0.0), alpha);
    }
    return o;
}

float4 VfxDistortPSMain(VfxPSIn input) : SV_Target0 {
    float4 t = gAlbedoTex.Sample(gAlbedoSampler, input.uv);
    float2 n = t.rg * 2.0 - 1.0;
    float ca = cos(input.params.w);
    float sa = sin(input.params.w);
    float2 rn = float2(n.x * ca - n.y * sa, n.x * sa + n.y * ca);
    float mask = t.a * input.color.a;
    float2 off = rn * gGridAndBoost.w * mask;
    // Negate Y for D3D11 screen +V downward convention
    return float4(off.x, -off.y, 0.0, 1.0);
}
)HLSL";

constexpr const char kVfxPostHlslSource[] = R"HLSL(
cbuffer VfxPostCB : register(b0) {
    float4 gHalfPixelBloom; // xy = 0.5/srcSize, z = bloomStrength, w = enableBloom
    float4 gVpUvRect;       // xy = vpOriginUv, zw = vpSizeUv
    float4 gVpUvBounds;     // xy = minUv, zw = maxUv
};

Texture2D gSrcTex0 : register(t0);
Texture2D gSrcTex1 : register(t1);
Texture2D gSrcTex2 : register(t2);

SamplerState gLinearClamp : register(s0);

struct FullscreenVSOut {
    float4 pos : SV_Position;
    float2 uv  : TEXCOORD0;
};

FullscreenVSOut VfxFullscreenVSMain(uint vid : SV_VertexID) {
    FullscreenVSOut o;
    float2 uv = float2((vid == 1u) ? 2.0 : 0.0, (vid == 2u) ? 2.0 : 0.0);
    o.uv = uv;
    o.pos = float4(uv.x * 2.0 - 1.0, 1.0 - uv.y * 2.0, 0.0, 1.0);
    return o;
}

float4 VfxKawaseDownPSMain(FullscreenVSOut input) : SV_Target0 {
    float2 hp = gHalfPixelBloom.xy;
    float4 sum = gSrcTex0.Sample(gLinearClamp, input.uv) * 4.0;
    sum += gSrcTex0.Sample(gLinearClamp, input.uv - hp);
    sum += gSrcTex0.Sample(gLinearClamp, input.uv + hp);
    sum += gSrcTex0.Sample(gLinearClamp, input.uv + float2(hp.x, -hp.y));
    sum += gSrcTex0.Sample(gLinearClamp, input.uv - float2(hp.x, -hp.y));
    return sum * (1.0 / 8.0);
}

float4 VfxKawaseUpPSMain(FullscreenVSOut input) : SV_Target0 {
    float2 hp = gHalfPixelBloom.xy;
    float4 sum = gSrcTex0.Sample(gLinearClamp, input.uv + float2(-hp.x * 2.0, 0.0));
    sum += gSrcTex0.Sample(gLinearClamp, input.uv + float2(-hp.x, hp.y)) * 2.0;
    sum += gSrcTex0.Sample(gLinearClamp, input.uv + float2(0.0, hp.y * 2.0));
    sum += gSrcTex0.Sample(gLinearClamp, input.uv + float2(hp.x, hp.y)) * 2.0;
    sum += gSrcTex0.Sample(gLinearClamp, input.uv + float2(hp.x * 2.0, 0.0));
    sum += gSrcTex0.Sample(gLinearClamp, input.uv + float2(hp.x, -hp.y)) * 2.0;
    sum += gSrcTex0.Sample(gLinearClamp, input.uv + float2(0.0, -hp.y * 2.0));
    sum += gSrcTex0.Sample(gLinearClamp, input.uv + float2(-hp.x, -hp.y)) * 2.0;
    return sum * (1.0 / 12.0);
}

// Applies quarter-res heat/shockwave distortion to pre-FXAA scene copy + optional bloom add.
float4 VfxCompositePSMain(FullscreenVSOut input) : SV_Target0 {
    float2 sceneUv = gVpUvRect.xy + input.uv * gVpUvRect.zw;
    float2 off = gSrcTex2.Sample(gLinearClamp, sceneUv).rg;
    float2 sampleUv = clamp(sceneUv + off, gVpUvBounds.xy, gVpUvBounds.zw);
    float4 sceneCol = gSrcTex0.Sample(gLinearClamp, sampleUv);
    if (gHalfPixelBloom.w > 0.5) {
        float3 bloom = gSrcTex1.Sample(gLinearClamp, sceneUv).rgb;
        sceneCol.rgb += bloom * gHalfPixelBloom.z;
    }
    return float4(sceneCol.rgb, 1.0);
}

// Pure additive bloom composite when heat distortion is inactive (avoids full-res scene copy).
float4 VfxBloomAddPSMain(FullscreenVSOut input) : SV_Target0 {
    float2 sceneUv = gVpUvRect.xy + input.uv * gVpUvRect.zw;
    float3 bloom = gSrcTex0.Sample(gLinearClamp, sceneUv).rgb * gHalfPixelBloom.z;
    return float4(bloom, 1.0);
}
)HLSL";

bool CompileVfxShaderBytecode(
    const char* source,
    const char* sourceName,
    const char* entryPoint,
    const char* target,
    std::vector<uint8_t>& outBytecode
) {
    outBytecode.clear();
    static std::mutex s_cacheMutex;
    static std::unordered_map<std::string, std::vector<uint8_t>> s_bytecodeCache;

    const std::string key = std::string(sourceName) + "|" + entryPoint + "|" + target;
    {
        std::lock_guard<std::mutex> lock(s_cacheMutex);
        auto it = s_bytecodeCache.find(key);
        if (it != s_bytecodeCache.end()) {
            outBytecode = it->second;
            return !outBytecode.empty();
        }
    }

    const UINT flags = D3DCOMPILE_ENABLE_STRICTNESS | D3DCOMPILE_OPTIMIZATION_LEVEL3;
    ID3DBlob* blob = nullptr;
    ID3DBlob* errBlob = nullptr;
    const HRESULT hr = D3DCompile(
        source,
        std::strlen(source),
        sourceName,
        nullptr,
        nullptr,
        entryPoint,
        target,
        flags,
        0u,
        &blob,
        &errBlob
    );
    if (FAILED(hr) || !blob || !blob->GetBufferPointer() || blob->GetBufferSize() == 0u) {
        if (errBlob && errBlob->GetBufferPointer()) {
            BW_LOG_ERROR(
                "D3DCompile(%s:%s, %s) failed (hr=0x%08X): %s",
                sourceName,
                entryPoint,
                target,
                static_cast<unsigned>(hr),
                static_cast<const char*>(errBlob->GetBufferPointer())
            );
        } else {
            BW_LOG_ERROR(
                "D3DCompile(%s:%s, %s) failed (hr=0x%08X)",
                sourceName,
                entryPoint,
                target,
                static_cast<unsigned>(hr)
            );
        }
        SafeReleaseVfx(errBlob);
        SafeReleaseVfx(blob);
        return false;
    }

    const auto* ptr = static_cast<const uint8_t*>(blob->GetBufferPointer());
    outBytecode.assign(ptr, ptr + blob->GetBufferSize());
    SafeReleaseVfx(errBlob);
    SafeReleaseVfx(blob);

    {
        std::lock_guard<std::mutex> lock(s_cacheMutex);
        s_bytecodeCache[key] = outBytecode;
    }
    return true;
}

uint64_t Fnv1a64Update(uint64_t h, const void* data, size_t size) noexcept {
    const auto* bytes = static_cast<const uint8_t*>(data);
    for (size_t i = 0u; i < size; ++i) {
        h ^= static_cast<uint64_t>(bytes[i]);
        h *= 1099511628211ull;
    }
    return h;
}

bool ReadFileToString(const std::wstring& path, std::string& outText) {
    std::ifstream ifs(path.c_str(), std::ios::binary);
    if (!ifs.is_open()) {
        return false;
    }
    std::ostringstream oss;
    oss << ifs.rdbuf();
    outText = oss.str();
    return true;
}

std::wstring JoinPath(const std::wstring& base, const wchar_t* suffix) {
    if (base.empty()) {
        return std::wstring(suffix ? suffix : L"");
    }
    std::wstring p = base;
    if (p.back() != L'\\' && p.back() != L'/') {
        p.push_back(L'\\');
    }
    if (suffix) {
        p += suffix;
    }
    return p;
}

void PushQuadVerts(
    std::vector<VfxVertex>& dst,
    const float p0[3],
    const float p1[3],
    const float p2[3],
    const float p3[3],
    const float col[4],
    float frameF,
    float bbT,
    float emS,
    float rotR
) {
    const float* pts[6] = {p0, p1, p2, p0, p2, p3};
    static constexpr float uvs[6][2] = {
        {0.0f, 1.0f}, {1.0f, 1.0f}, {1.0f, 0.0f},
        {0.0f, 1.0f}, {1.0f, 0.0f}, {0.0f, 0.0f},
    };
    for (int i = 0; i < 6; ++i) {
        VfxVertex v{};
        v.pos[0] = pts[i][0];
        v.pos[1] = pts[i][1];
        v.pos[2] = pts[i][2];
        v.uv[0] = uvs[i][0];
        v.uv[1] = uvs[i][1];
        v.color[0] = col[0];
        v.color[1] = col[1];
        v.color[2] = col[2];
        v.color[3] = col[3];
        v.params[0] = frameF;
        v.params[1] = bbT;
        v.params[2] = emS;
        v.params[3] = rotR;
        dst.push_back(v);
    }
}

} // namespace

// ---------------------------------------------------------------------------
// Curve Evaluators
// ---------------------------------------------------------------------------

float VfxScalarCurve::Eval(float u, float defVal) const noexcept {
    if (count == 0u) {
        return defVal;
    }
    if (u <= t[0]) {
        return v[0];
    }
    const uint32_t last = count - 1u;
    if (u >= t[last]) {
        return v[last];
    }
    for (uint32_t i = 0u; i < last; ++i) {
        if (u >= t[i] && u <= t[i + 1u]) {
            const float span = t[i + 1u] - t[i];
            const float f = (span > 1.0e-6f) ? ((u - t[i]) / span) : 0.0f;
            return v[i] + (v[i + 1u] - v[i]) * f;
        }
    }
    return v[last];
}

void VfxVec3Curve::Eval(float u, const float defVal[3], float out[3]) const noexcept {
    if (count == 0u) {
        out[0] = defVal[0];
        out[1] = defVal[1];
        out[2] = defVal[2];
        return;
    }
    if (u <= t[0]) {
        out[0] = v[0][0];
        out[1] = v[0][1];
        out[2] = v[0][2];
        return;
    }
    const uint32_t last = count - 1u;
    if (u >= t[last]) {
        out[0] = v[last][0];
        out[1] = v[last][1];
        out[2] = v[last][2];
        return;
    }
    for (uint32_t i = 0u; i < last; ++i) {
        if (u >= t[i] && u <= t[i + 1u]) {
            const float span = t[i + 1u] - t[i];
            const float f = (span > 1.0e-6f) ? ((u - t[i]) / span) : 0.0f;
            out[0] = v[i][0] + (v[i + 1u][0] - v[i][0]) * f;
            out[1] = v[i][1] + (v[i + 1u][1] - v[i][1]) * f;
            out[2] = v[i][2] + (v[i + 1u][2] - v[i][2]) * f;
            return;
        }
    }
    out[0] = v[last][0];
    out[1] = v[last][1];
    out[2] = v[last][2];
}

// ---------------------------------------------------------------------------
// Weather Volume Defaults & Terrain Height Lookup
// ---------------------------------------------------------------------------

VfxWeatherVolumeSpec VfxWeatherVolumeSpec::MakeDefaultRain() {
    VfxWeatherVolumeSpec s{};
    s.mode = VfxWeatherMode::Rain;
    s.streakTex = "vfx_weather_rain_streak";
    s.splashTex = "vfx_weather_splash_ring";
    s.flakeTex = "vfx_weather_snow_sheet";
    s.flakeGridCols = 1u;
    s.flakeGridRows = 1u;
    s.nearCount = 560u;
    s.nearBox[0] = 26.0f; s.nearBox[1] = 26.0f; s.nearBox[2] = 20.0f;
    s.farCount = 680u;
    s.farBox[0] = 48.0f; s.farBox[1] = 48.0f; s.farBox[2] = 24.0f;
    s.fallSpeed = VfxRange{22.0f, 22.0f};
    s.windScale = 4.8f;
    s.streakLength = VfxRange{1.25f, 2.20f};
    s.streakWidth = VfxRange{0.032f, 0.052f};
    s.nearAlpha = 0.39f;
    s.farAlpha = 0.26f;
    s.color[0] = 0.84f; s.color[1] = 0.90f; s.color[2] = 0.98f;
    s.sunWeight = 0.95f;
    s.ambientWeight = 0.95f;
    s.dynLightWeight = 2.70f;
    s.camFadeNear = 2.2f;
    s.camFadeSpan = 2.0f;
    s.softFadeDist = 0.32f;
    s.splashEnabled = true;
    s.splashGridExtent = 22.0f;
    s.splashCellSize = 2.3f;
    s.splashCycleSec = 0.38f;
    s.splashSize = VfxRange{0.10f, 0.44f};
    s.splashAlpha = 0.32f;
    s.splashProbability = 0.64f;
    return s;
}

VfxWeatherVolumeSpec VfxWeatherVolumeSpec::MakeDefaultSnow() {
    VfxWeatherVolumeSpec s{};
    s.mode = VfxWeatherMode::Snow;
    s.streakTex = "vfx_weather_rain_streak";
    s.splashTex = "vfx_weather_splash_ring";
    s.flakeTex = "vfx_weather_snow_sheet";
    s.flakeGridCols = 4u;
    s.flakeGridRows = 4u;
    s.nearCount = 560u;
    s.nearBox[0] = 24.0f; s.nearBox[1] = 24.0f; s.nearBox[2] = 18.0f;
    s.farCount = 760u;
    s.farBox[0] = 48.0f; s.farBox[1] = 48.0f; s.farBox[2] = 22.0f;
    s.fallSpeed = VfxRange{1.85f, 3.15f};
    s.windScale = 3.8f;
    s.flutterAmp = VfxRange{0.48f, 1.05f};
    s.flutterFreq = VfxRange{1.1f, 2.3f};
    s.flakeSize = VfxRange{0.13f, 0.26f};
    s.farFlakeSize = VfxRange{0.18f, 0.34f};
    s.nearAlpha = 0.82f;
    s.farAlpha = 0.56f;
    s.color[0] = 0.86f; s.color[1] = 0.91f; s.color[2] = 0.98f;
    s.sunWeight = 0.82f;
    s.ambientWeight = 0.85f;
    s.dynLightWeight = 2.10f;
    s.camFadeNear = 2.2f;
    s.camFadeSpan = 2.2f;
    s.softFadeDist = 0.40f;
    s.splashEnabled = false;
    return s;
}

float SampleWeatherTerrainZ(const BwDx7WeatherState& state, float wx, float wy) noexcept {
    const float fallback = std::isfinite(state.terrainFallbackZ) ? state.terrainFallbackZ : 0.0f;
    if ((state.flags & dx7_bridge::kWeatherFlagHasTerrainGrid) == 0u) {
        return fallback;
    }
    if (!std::isfinite(wx) || !std::isfinite(wy) ||
        !std::isfinite(state.terrainCenterX) || !std::isfinite(state.terrainCenterY) ||
        !std::isfinite(state.terrainHalfExtent) || state.terrainHalfExtent <= 1.0e-4f) {
        return fallback;
    }
    constexpr uint32_t kDim = dx7_bridge::kWeatherTerrainGridDim;
    constexpr float kMaxIdx = static_cast<float>(kDim - 1u);
    const float invSpan = 1.0f / (2.0f * state.terrainHalfExtent);
    const float u = std::clamp((wx - (state.terrainCenterX - state.terrainHalfExtent)) * invSpan, 0.0f, 1.0f);
    const float v = std::clamp((wy - (state.terrainCenterY - state.terrainHalfExtent)) * invSpan, 0.0f, 1.0f);

    const float fx = u * kMaxIdx;
    const float fy = v * kMaxIdx;
    const uint32_t x0 = std::min<uint32_t>(static_cast<uint32_t>(fx), kDim - 1u);
    const uint32_t y0 = std::min<uint32_t>(static_cast<uint32_t>(fy), kDim - 1u);
    const uint32_t x1 = std::min<uint32_t>(x0 + 1u, kDim - 1u);
    const uint32_t y1 = std::min<uint32_t>(y0 + 1u, kDim - 1u);
    const float tx = fx - static_cast<float>(x0);
    const float ty = fy - static_cast<float>(y0);

    const float z00 = state.terrainZ[y0 * kDim + x0];
    const float z10 = state.terrainZ[y0 * kDim + x1];
    const float z01 = state.terrainZ[y1 * kDim + x0];
    const float z11 = state.terrainZ[y1 * kDim + x1];
    if (!std::isfinite(z00) || !std::isfinite(z10) || !std::isfinite(z01) || !std::isfinite(z11)) {
        return fallback;
    }
    const float z0 = z00 + (z10 - z00) * tx;
    const float z1 = z01 + (z11 - z01) * tx;
    return z0 + (z1 - z0) * ty;
}

// ---------------------------------------------------------------------------
// Pure Fail-Closed vfx_schema_v1 Parsers
// ---------------------------------------------------------------------------

bool ParseVfxPresetJson(
    std::string_view jsonText,
    VfxPresetSpec& outPreset,
    std::string* outError
) {
    outPreset = VfxPresetSpec{};
    if (jsonText.empty()) {
        return FailVfx(outError, "VFX preset JSON is empty");
    }

    VfxJsonValue root;
    std::string parseErr;
    VfxJsonParser parser(jsonText.data(), jsonText.size());
    if (!parser.Parse(root, parseErr)) {
        return FailVfxStr(outError, std::move(parseErr));
    }
    if (root.type != VfxJsonValue::Type::Object) {
        return FailVfx(outError, "VFX preset root must be a JSON object");
    }

    const VfxJsonValue* verVal = root.Find("schemaVersion");
    if (!verVal || verVal->type != VfxJsonValue::Type::Number ||
        !IsFiniteFloat(verVal->numVal) || verVal->numVal != static_cast<double>(kVfxSchemaVersion)) {
        return FailVfx(outError, "VFX preset schemaVersion must be 1");
    }
    outPreset.schemaVersion = kVfxSchemaVersion;

    const VfxJsonValue* idVal = root.Find("id");
    if (!idVal || idVal->type != VfxJsonValue::Type::String || !IsSafeVfxIdentifier(idVal->strVal)) {
        return FailVfx(outError, "VFX preset requires a valid non-empty 'id'");
    }
    outPreset.id = idVal->strVal;

    if (const VfxJsonValue* catVal = root.Find("category")) {
        if (catVal->type != VfxJsonValue::Type::String) {
            return FailVfx(outError, "VFX preset 'category' must be a string");
        }
        outPreset.category = catVal->strVal;
    }

    if (!ReadOptBool(root, "looping", outPreset.looping, outError)) return false;
    if (!ReadOptFloat(root, "duration", outPreset.duration, 1.0e-3f, 600.0f, outError)) return false;
    if (!ReadOptFloat(root, "defaultScale", outPreset.defaultScale, 1.0e-3f, 100.0f, outError)) return false;

    if (const VfxJsonValue* wvVal = root.Find("weatherVolume")) {
        if (wvVal->type != VfxJsonValue::Type::Object) {
            return FailVfx(outError, "VFX preset 'weatherVolume' must be an object");
        }
        const VfxJsonValue* modeVal = wvVal->Find("mode");
        if (!modeVal || modeVal->type != VfxJsonValue::Type::String) {
            return FailVfx(outError, "VFX weatherVolume requires string 'mode'");
        }
        if (modeVal->strVal == "rain") {
            outPreset.weatherVolume = VfxWeatherVolumeSpec::MakeDefaultRain();
        } else if (modeVal->strVal == "snow") {
            outPreset.weatherVolume = VfxWeatherVolumeSpec::MakeDefaultSnow();
        } else {
            return FailVfx(outError, "VFX weatherVolume 'mode' must be 'rain' or 'snow'");
        }
        outPreset.hasWeatherVolume = true;
        VfxWeatherVolumeSpec& wv = outPreset.weatherVolume;

        if (!ReadOptSafeId(*wvVal, "streakTex", wv.streakTex, outError)) return false;
        if (!ReadOptSafeId(*wvVal, "splashTex", wv.splashTex, outError)) return false;
        if (!ReadOptSafeId(*wvVal, "flakeTex", wv.flakeTex, outError)) return false;
        if (const VfxJsonValue* fgVal = wvVal->Find("flakeGrid")) {
            if (fgVal->type != VfxJsonValue::Type::Array || fgVal->arrVal.size() != 2u ||
                fgVal->arrVal[0].type != VfxJsonValue::Type::Number ||
                fgVal->arrVal[1].type != VfxJsonValue::Type::Number ||
                !IsFiniteFloat(fgVal->arrVal[0].numVal) ||
                !IsFiniteFloat(fgVal->arrVal[1].numVal)) {
                return FailVfx(outError, "VFX weatherVolume 'flakeGrid' must be [cols, rows]");
            }
            const int cols = static_cast<int>(std::lround(fgVal->arrVal[0].numVal));
            const int rows = static_cast<int>(std::lround(fgVal->arrVal[1].numVal));
            if (cols < 1 || cols > 64 || rows < 1 || rows > 64) {
                return FailVfx(outError, "VFX weatherVolume 'flakeGrid' out of [1..64]");
            }
            wv.flakeGridCols = static_cast<uint32_t>(cols);
            wv.flakeGridRows = static_cast<uint32_t>(rows);
        }
        if (!ReadOptUint(*wvVal, "nearCount", wv.nearCount, 0u, 4096u, outError)) return false;
        if (!ReadOptVec3(*wvVal, "nearBox", wv.nearBox, 0.5f, 500.0f, outError)) return false;
        if (!ReadOptUint(*wvVal, "farCount", wv.farCount, 0u, 4096u, outError)) return false;
        if (!ReadOptVec3(*wvVal, "farBox", wv.farBox, 0.5f, 500.0f, outError)) return false;
        if (!ReadOptRange(*wvVal, "fallSpeed", wv.fallSpeed, 0.05f, 200.0f, nullptr, outError)) return false;
        if (!ReadOptFloat(*wvVal, "windScale", wv.windScale, 0.0f, 50.0f, outError)) return false;
        if (!ReadOptRange(*wvVal, "flutterAmp", wv.flutterAmp, 0.0f, 20.0f, nullptr, outError)) return false;
        if (!ReadOptRange(*wvVal, "flutterFreq", wv.flutterFreq, 0.0f, 30.0f, nullptr, outError)) return false;
        if (!ReadOptRange(*wvVal, "streakLength", wv.streakLength, 0.05f, 20.0f, nullptr, outError)) return false;
        if (!ReadOptRange(*wvVal, "streakWidth", wv.streakWidth, 0.005f, 5.0f, nullptr, outError)) return false;
        if (!ReadOptRange(*wvVal, "flakeSize", wv.flakeSize, 0.01f, 5.0f, nullptr, outError)) return false;
        if (!ReadOptRange(*wvVal, "farFlakeSize", wv.farFlakeSize, 0.01f, 5.0f, nullptr, outError)) return false;
        if (!ReadOptFloat(*wvVal, "nearAlpha", wv.nearAlpha, 0.0f, 2.0f, outError)) return false;
        if (!ReadOptFloat(*wvVal, "farAlpha", wv.farAlpha, 0.0f, 2.0f, outError)) return false;
        if (!ReadOptVec3(*wvVal, "color", wv.color, 0.0f, 4.0f, outError)) return false;
        if (!ReadOptFloat(*wvVal, "sunWeight", wv.sunWeight, 0.0f, 16.0f, outError)) return false;
        if (!ReadOptFloat(*wvVal, "ambientWeight", wv.ambientWeight, 0.0f, 16.0f, outError)) return false;
        if (!ReadOptFloat(*wvVal, "dynLightWeight", wv.dynLightWeight, 0.0f, 16.0f, outError)) return false;
        if (!ReadOptFloat(*wvVal, "camFadeNear", wv.camFadeNear, 0.0f, 50.0f, outError)) return false;
        if (!ReadOptFloat(*wvVal, "camFadeSpan", wv.camFadeSpan, 0.01f, 50.0f, outError)) return false;
        if (!ReadOptFloat(*wvVal, "softFadeDist", wv.softFadeDist, 0.0f, 100.0f, outError)) return false;
        if (!ReadOptBool(*wvVal, "splashEnabled", wv.splashEnabled, outError)) return false;
        if (!ReadOptFloat(*wvVal, "splashGridExtent", wv.splashGridExtent, 1.0f, 200.0f, outError)) return false;
        if (!ReadOptFloat(*wvVal, "splashCellSize", wv.splashCellSize, 0.5f, 50.0f, outError)) return false;
        if (!ReadOptFloat(*wvVal, "splashCycleSec", wv.splashCycleSec, 0.05f, 10.0f, outError)) return false;
        if (!ReadOptRange(*wvVal, "splashSize", wv.splashSize, 0.01f, 10.0f, nullptr, outError)) return false;
        if (!ReadOptFloat(*wvVal, "splashAlpha", wv.splashAlpha, 0.0f, 2.0f, outError)) return false;
        if (!ReadOptFloat(*wvVal, "splashProbability", wv.splashProbability, 0.0f, 1.0f, outError)) return false;
    }

    const VfxJsonValue* layersVal = root.Find("layers");
    if (!layersVal || layersVal->type != VfxJsonValue::Type::Array ||
        (!outPreset.hasWeatherVolume && layersVal->arrVal.empty()) ||
        layersVal->arrVal.size() > kVfxMaxLayersPerPreset) {
        return FailVfx(outError, "VFX preset 'layers' must be a non-empty array (<= 32 layers)");
    }

    outPreset.layers.reserve(layersVal->arrVal.size());
    for (size_t li = 0u; li < layersVal->arrVal.size(); ++li) {
        const VfxJsonValue& lObj = layersVal->arrVal[li];
        if (lObj.type != VfxJsonValue::Type::Object) {
            return FailVfx(outError, "VFX layer entry must be an object");
        }

        VfxLayerSpec layer{};
        if (const VfxJsonValue* nameVal = lObj.Find("name")) {
            if (nameVal->type != VfxJsonValue::Type::String) {
                return FailVfx(outError, "VFX layer 'name' must be a string");
            }
            layer.name = nameVal->strVal;
        }
        if (!ReadOptBool(lObj, "enabled", layer.enabled, outError)) return false;

        const VfxJsonValue* typeVal = lObj.Find("type");
        if (!typeVal || typeVal->type != VfxJsonValue::Type::String ||
            !ParseLayerTypeEnum(typeVal->strVal, layer.type)) {
            return FailVfx(outError, "VFX layer has missing or invalid 'type'");
        }

        layer.blend = (layer.type == VfxLayerType::DistortionRing)
            ? VfxBlendMode::Distortion
            : VfxBlendMode::Alpha;
        if (const VfxJsonValue* blendVal = lObj.Find("blend")) {
            if (blendVal->type != VfxJsonValue::Type::String ||
                !ParseBlendModeEnum(blendVal->strVal, layer.blend)) {
                return FailVfx(outError, "VFX layer has invalid 'blend' enum");
            }
        }

        if (const VfxJsonValue* sortVal = lObj.Find("sortOrder")) {
            if (sortVal->type != VfxJsonValue::Type::Number || !IsFiniteFloat(sortVal->numVal)) {
                return FailVfx(outError, "VFX layer 'sortOrder' must be a finite number");
            }
            layer.sortOrder = static_cast<int32_t>(std::lround(sortVal->numVal));
        }

        layer.duration = outPreset.duration;
        if (const VfxJsonValue* timingVal = lObj.Find("timing")) {
            if (timingVal->type != VfxJsonValue::Type::Object) {
                return FailVfx(outError, "VFX layer 'timing' must be an object");
            }
            if (!ReadOptFloat(*timingVal, "delay", layer.delay, 0.0f, 600.0f, outError)) return false;
            if (timingVal->Find("duration") != nullptr) {
                layer.hasDuration = true;
                if (!ReadOptFloat(*timingVal, "duration", layer.duration, 1.0e-3f, 600.0f, outError)) return false;
            }
            if (!ReadOptRange(*timingVal, "burstCount", layer.burstCount, 0.0f, 512.0f, &layer.hasBurstCount, outError)) {
                return false;
            }
            if (!ReadOptFloat(*timingVal, "spawnRate", layer.spawnRate, 0.0f, 2000.0f, outError)) return false;
        }

        if (const VfxJsonValue* spawnVal = lObj.Find("spawn")) {
            if (spawnVal->type != VfxJsonValue::Type::Object) {
                return FailVfx(outError, "VFX layer 'spawn' must be an object");
            }
            if (const VfxJsonValue* shapeVal = spawnVal->Find("shape")) {
                if (shapeVal->type != VfxJsonValue::Type::String ||
                    !ParseSpawnShapeEnum(shapeVal->strVal, layer.shape)) {
                    return FailVfx(outError, "VFX layer has invalid 'spawn.shape' enum");
                }
            }
            if (!ReadOptRange(*spawnVal, "radius", layer.radius, 0.0f, 500.0f, nullptr, outError)) return false;
            if (!ReadOptFloat(*spawnVal, "zOffset", layer.zOffset, -100.0f, 100.0f, outError)) return false;
            if (!ReadOptRange(*spawnVal, "speed", layer.speed, -500.0f, 500.0f, nullptr, outError)) return false;
            if (!ReadOptFloat(*spawnVal, "coneAngleDeg", layer.coneAngleDeg, 0.0f, 180.0f, outError)) return false;
            if (!ReadOptBool(*spawnVal, "alignToForward", layer.alignToForward, outError)) return false;
            if (!ReadOptRange(*spawnVal, "life", layer.life, 1.0e-3f, 120.0f, nullptr, outError)) return false;
            if (!ReadOptRange(*spawnVal, "size", layer.size, 1.0e-4f, 500.0f, nullptr, outError)) return false;
            if (!ReadOptRange(*spawnVal, "rotationDeg", layer.rotationDeg, -3600.0f, 3600.0f, nullptr, outError)) return false;
            if (!ReadOptRange(*spawnVal, "angularVelDeg", layer.angularVelDeg, -3600.0f, 3600.0f, nullptr, outError)) return false;
            if (!ReadOptFloat(*spawnVal, "velocityStretch", layer.velocityStretch, 0.0f, 10.0f, outError)) return false;
            if (!ReadOptFloat(*spawnVal, "minSegmentDist", layer.minSegmentDist, 0.05f, 50.0f, outError)) return false;
        }

        if (const VfxJsonValue* physVal = lObj.Find("physics")) {
            if (physVal->type != VfxJsonValue::Type::Object) {
                return FailVfx(outError, "VFX layer 'physics' must be an object");
            }
            if (!ReadOptFloat(*physVal, "gravity", layer.gravity, -200.0f, 200.0f, outError)) return false;
            if (!ReadOptFloat(*physVal, "drag", layer.drag, 0.0f, 100.0f, outError)) return false;
            if (!ReadOptFloat(*physVal, "buoyancy", layer.buoyancy, -200.0f, 200.0f, outError)) return false;
            if (!ReadOptFloat(*physVal, "windFactor", layer.windFactor, -20.0f, 20.0f, outError)) return false;
            if (!ReadOptFloat(*physVal, "turbulenceAmp", layer.turbulenceAmp, 0.0f, 100.0f, outError)) return false;
            if (!ReadOptFloat(*physVal, "turbulenceFreq", layer.turbulenceFreq, 0.0f, 100.0f, outError)) return false;
            if (!ReadOptFloat(*physVal, "terrainBounce", layer.terrainBounce, 0.0f, 1.0f, outError)) return false;
            if (!ReadOptFloat(*physVal, "bounceDamping", layer.bounceDamping, 0.0f, 1.0f, outError)) return false;
            if (!ReadOptBool(*physVal, "killBelowGround", layer.killBelowGround, outError)) return false;
        }

        if (const VfxJsonValue* matVal = lObj.Find("material")) {
            if (matVal->type != VfxJsonValue::Type::Object) {
                return FailVfx(outError, "VFX layer 'material' must be an object");
            }
            if (const VfxJsonValue* albVal = matVal->Find("albedoTex")) {
                if (albVal->type != VfxJsonValue::Type::String ||
                    (!albVal->strVal.empty() && !IsSafeVfxIdentifier(albVal->strVal))) {
                    return FailVfx(outError, "VFX layer 'material.albedoTex' invalid");
                }
                layer.albedoTex = albVal->strVal;
            }
            if (const VfxJsonValue* lmVal = matVal->Find("lightmapTex")) {
                if (lmVal->type != VfxJsonValue::Type::String ||
                    (!lmVal->strVal.empty() && !IsSafeVfxIdentifier(lmVal->strVal))) {
                    return FailVfx(outError, "VFX layer 'material.lightmapTex' invalid");
                }
                layer.lightmapTex = lmVal->strVal;
            }
            if (const VfxJsonValue* gridVal = matVal->Find("grid")) {
                if (gridVal->type != VfxJsonValue::Type::Array || gridVal->arrVal.size() != 2u ||
                    gridVal->arrVal[0].type != VfxJsonValue::Type::Number ||
                    gridVal->arrVal[1].type != VfxJsonValue::Type::Number ||
                    !IsFiniteFloat(gridVal->arrVal[0].numVal) ||
                    !IsFiniteFloat(gridVal->arrVal[1].numVal)) {
                    return FailVfx(outError, "VFX layer 'material.grid' must be [cols, rows]");
                }
                const int cols = static_cast<int>(std::lround(gridVal->arrVal[0].numVal));
                const int rows = static_cast<int>(std::lround(gridVal->arrVal[1].numVal));
                if (cols < 1 || cols > 64 || rows < 1 || rows > 64) {
                    return FailVfx(outError, "VFX layer 'material.grid' dimensions out of [1..64]");
                }
                layer.gridCols = static_cast<uint32_t>(cols);
                layer.gridRows = static_cast<uint32_t>(rows);
            }
            if (!ReadOptRange(*matVal, "frameStart", layer.frameStart, 0.0f, 4096.0f, nullptr, outError)) return false;
            if (!ReadOptFloat(*matVal, "frameRate", layer.frameRate, 0.0f, 240.0f, outError)) return false;
            if (!ReadOptBool(*matVal, "frameCrossfade", layer.frameCrossfade, outError)) return false;
            if (!ReadOptBool(*matVal, "litSmoke", layer.litSmoke, outError)) return false;
            if (!ReadOptFloat(*matVal, "sunLightWeight", layer.sunLightWeight, 0.0f, 16.0f, outError)) return false;
            if (!ReadOptFloat(*matVal, "ambientWeight", layer.ambientWeight, 0.0f, 16.0f, outError)) return false;
            if (!ReadOptFloat(*matVal, "dynamicLightWeight", layer.dynamicLightWeight, 0.0f, 16.0f, outError)) return false;
            if (!ReadOptFloat(*matVal, "transmissionWeight", layer.transmissionWeight, 0.0f, 16.0f, outError)) return false;
            if (!ReadOptFloat(*matVal, "softFadeDist", layer.softFadeDist, 0.0f, 100.0f, outError)) return false;
            if (!ReadOptFloat(*matVal, "emissiveBoost", layer.emissiveBoost, 0.0f, 64.0f, outError)) return false;
            if (!ReadOptFloat(*matVal, "distortionStrength", layer.distortionStrength, 0.0f, 1.0f, outError)) return false;
        }

        if (const VfxJsonValue* curvesVal = lObj.Find("curves")) {
            if (curvesVal->type != VfxJsonValue::Type::Object) {
                return FailVfx(outError, "VFX layer 'curves' must be an object");
            }
            if (!ParseScalarCurve(*curvesVal, "sizeOverLife", layer.sizeOverLife, outError)) return false;
            if (!ParseScalarCurve(*curvesVal, "alphaOverLife", layer.alphaOverLife, outError)) return false;
            if (!ParseVec3Curve(*curvesVal, "colorOverLife", layer.colorOverLife, outError)) return false;
            if (!ParseScalarCurve(*curvesVal, "blackbodyTempOverLife", layer.blackbodyTempOverLife, outError)) return false;
            if (!ParseScalarCurve(*curvesVal, "emissiveOverLife", layer.emissiveOverLife, outError)) return false;
            if (!ParseScalarCurve(*curvesVal, "intensityOverLife", layer.intensityOverLife, outError)) return false;
            if (!ParseScalarCurve(*curvesVal, "radiusOverLife", layer.radiusOverLife, outError)) return false;
        }

        outPreset.layers.push_back(std::move(layer));
    }

    outPreset.sortedLayerIndices.resize(outPreset.layers.size());
    for (uint32_t i = 0u; i < static_cast<uint32_t>(outPreset.layers.size()); ++i) {
        outPreset.sortedLayerIndices[i] = i;
    }
    std::stable_sort(
        outPreset.sortedLayerIndices.begin(),
        outPreset.sortedLayerIndices.end(),
        [&](uint32_t a, uint32_t b) {
            return outPreset.layers[a].sortOrder < outPreset.layers[b].sortOrder;
        }
    );

    // Select the single primary bolt layer for direct origin -> endPos TracerAmmo segments:
    // prefer the first enabled SparkStreak with alignToForward==true (e.g. tracer_unborn plasma_bolt),
    // falling back to the first enabled SparkStreak layer.
    outPreset.primarySegmentLayerIdx = 0xFFFFFFFFu;
    uint32_t firstSparkIdx = 0xFFFFFFFFu;
    for (uint32_t i = 0u; i < static_cast<uint32_t>(outPreset.layers.size()); ++i) {
        const VfxLayerSpec& l = outPreset.layers[i];
        if (!l.enabled || l.type != VfxLayerType::SparkStreak) {
            continue;
        }
        if (firstSparkIdx == 0xFFFFFFFFu) {
            firstSparkIdx = i;
        }
        if (l.alignToForward) {
            outPreset.primarySegmentLayerIdx = i;
            break;
        }
    }
    if (outPreset.primarySegmentLayerIdx == 0xFFFFFFFFu) {
        outPreset.primarySegmentLayerIdx = firstSparkIdx;
    }

    return true;
}

bool ParseVfxCatalogJson(
    std::string_view jsonText,
    VfxCatalogSpec& outCatalog,
    std::string* outError
) {
    outCatalog = VfxCatalogSpec{};
    if (jsonText.empty()) {
        return FailVfx(outError, "VFX catalog JSON is empty");
    }

    VfxJsonValue root;
    std::string parseErr;
    VfxJsonParser parser(jsonText.data(), jsonText.size());
    if (!parser.Parse(root, parseErr)) {
        return FailVfxStr(outError, std::move(parseErr));
    }
    if (root.type != VfxJsonValue::Type::Object) {
        return FailVfx(outError, "VFX catalog root must be an object");
    }

    const VfxJsonValue* verVal = root.Find("schemaVersion");
    if (!verVal || verVal->type != VfxJsonValue::Type::Number ||
        !IsFiniteFloat(verVal->numVal) || verVal->numVal != static_cast<double>(kVfxSchemaVersion)) {
        return FailVfx(outError, "VFX catalog schemaVersion must be 1");
    }
    outCatalog.schemaVersion = kVfxSchemaVersion;

    const VfxJsonValue* mappingsVal = root.Find("mappings");
    if (!mappingsVal || mappingsVal->type != VfxJsonValue::Type::Array) {
        return FailVfx(outError, "VFX catalog requires 'mappings' array");
    }

    outCatalog.mappings.reserve(mappingsVal->arrVal.size());
    for (const VfxJsonValue& mObj : mappingsVal->arrVal) {
        if (mObj.type != VfxJsonValue::Type::Object) {
            return FailVfx(outError, "VFX catalog mapping entry must be an object");
        }
        const VfxJsonValue* clsVal = mObj.Find("retailClass");
        const VfxJsonValue* preVal = mObj.Find("preset");
        if (!clsVal || clsVal->type != VfxJsonValue::Type::String || clsVal->strVal.empty() ||
            !preVal || preVal->type != VfxJsonValue::Type::String || preVal->strVal.empty()) {
            return FailVfx(outError, "VFX catalog mapping requires 'retailClass' and 'preset'");
        }

        VfxCatalogEntry entry{};
        entry.retailClass = clsVal->strVal;
        entry.classIdHash = dx7_bridge::HashVfxClassIdAscii(
            entry.retailClass.data(),
            entry.retailClass.size()
        );
        entry.presetId = preVal->strVal;
        entry.isSuppress = (entry.presetId == kVfxSuppressSentinel);
        if (!entry.isSuppress && !IsSafeVfxIdentifier(entry.presetId)) {
            return FailVfx(outError, "VFX catalog mapping has invalid preset id");
        }

        if (const VfxJsonValue* srVal = mObj.Find("sizeRange")) {
            if (srVal->type != VfxJsonValue::Type::Array || srVal->arrVal.size() != 2u ||
                srVal->arrVal[0].type != VfxJsonValue::Type::Number ||
                srVal->arrVal[1].type != VfxJsonValue::Type::Number ||
                !IsFiniteFloat(srVal->arrVal[0].numVal) ||
                !IsFiniteFloat(srVal->arrVal[1].numVal)) {
                return FailVfx(outError, "VFX catalog 'sizeRange' must be [min, max]");
            }
            const float lo = static_cast<float>(srVal->arrVal[0].numVal);
            const float hi = static_cast<float>(srVal->arrVal[1].numVal);
            if (!std::isfinite(lo) || !std::isfinite(hi) || lo >= hi) {
                return FailVfx(outError, "VFX catalog 'sizeRange' requires min < max");
            }
            entry.hasSizeRange = true;
            entry.sizeMin = lo;
            entry.sizeMax = hi;
        }

        if (!ReadOptFloat(mObj, "scaleMul", entry.scaleMul, 1.0e-3f, 100.0f, outError)) {
            return false;
        }

        outCatalog.mappings.push_back(std::move(entry));
    }

    return true;
}

// ---------------------------------------------------------------------------
// Dx7VfxPass Implementation
// ---------------------------------------------------------------------------

void Dx7VfxPass::RenderTargetPair::Release() noexcept {
    SafeReleaseVfx(srv);
    SafeReleaseVfx(rtv);
    SafeReleaseVfx(tex);
    width = 0u;
    height = 0u;
}

Dx7VfxPass::Dx7VfxPass() {
    particles_.resize(kVfxMaxParticles);
    distortionRings_.resize(kVfxMaxDistortionRings);
    ribbons_.resize(kVfxMaxRibbons);
    lights_.resize(kVfxMaxActiveLights);
    instances_.resize(kVfxMaxActiveInstances);
    vertScratch_.reserve(4096u);
    sortIdxScratch_.reserve(1024u);
    sortDistScratch_.reserve(1024u);
}

bool Dx7VfxPass::Initialize(ID3D11Device* device, D3D_FEATURE_LEVEL featureLevel) {
    Shutdown();
    if (!device) {
        return false;
    }
    device_ = device;
    featureLevel_ = featureLevel;

    if (!CreateShaders(featureLevel) || !CreateStaticResources()) {
        Shutdown();
        return false;
    }
    return true;
}

void Dx7VfxPass::Shutdown() noexcept {
    ResetSimulation();
    ReleaseRenderTargets();

    SafeReleaseVfx(fallbackLightmapSrv_);
    SafeReleaseVfx(fallbackLightmapTex_);
    SafeReleaseVfx(fallbackWhiteSrv_);
    SafeReleaseVfx(fallbackWhiteTex_);
    SafeReleaseVfx(sampPointClamp_);
    SafeReleaseVfx(sampLinearWrapU_);
    SafeReleaseVfx(sampLinearClamp_);
    SafeReleaseVfx(bsOpaque_);
    SafeReleaseVfx(bsBloomAdd_);
    SafeReleaseVfx(bsDistortAdd_);
    SafeReleaseVfx(bsAdditive_);
    SafeReleaseVfx(bsPremulAlpha_);
    SafeReleaseVfx(bsAlpha_);
    SafeReleaseVfx(dssDepthDisabled_);
    SafeReleaseVfx(dssDepthReadOnly_);
    SafeReleaseVfx(rsNoCull_);

    SafeReleaseVfx(vertexBuf_);
    vertexBufCapacity_ = 0u;
    vertexBufWritePos_ = 0u;
    SafeReleaseVfx(postCb_);
    SafeReleaseVfx(drawCb_);
    SafeReleaseVfx(frameCb_);

    SafeReleaseVfx(vfxInputLayout_);
    SafeReleaseVfx(bloomAddPs_);
    SafeReleaseVfx(compositePs_);
    SafeReleaseVfx(kawaseUpPs_);
    SafeReleaseVfx(kawaseDownPs_);
    SafeReleaseVfx(fullscreenVs_);
    SafeReleaseVfx(distortPs_);
    SafeReleaseVfx(vfxPs_);
    SafeReleaseVfx(vfxVs_);

    device_ = nullptr;
    readOnlyDsvCreateCount_ = 0u;
    loadedBaseDir_.clear();
    assetsLoadedOnce_ = false;
    lastReloadCheckMs_ = 0u;
    lastAssetsFingerprint_ = 0u;
    catalog_ = VfxCatalogSpec{};
    presets_.clear();
    presetIndexById_.clear();
}

bool Dx7VfxPass::CreateShaders(D3D_FEATURE_LEVEL featureLevel) {
    const char* psTarget = (featureLevel >= D3D_FEATURE_LEVEL_10_1) ? "ps_4_1" : "ps_4_0";

    std::vector<uint8_t> vfxVsBc;
    std::vector<uint8_t> vfxPsBc;
    std::vector<uint8_t> distortPsBc;
    std::vector<uint8_t> fsVsBc;
    std::vector<uint8_t> kawaseDownBc;
    std::vector<uint8_t> kawaseUpBc;
    std::vector<uint8_t> compBc;
    std::vector<uint8_t> bloomAddBc;

    if (!CompileVfxShaderBytecode(kVfxHlslSource, "bw_dx7_vfx.hlsl", "VfxVSMain", "vs_4_0", vfxVsBc) ||
        !CompileVfxShaderBytecode(kVfxHlslSource, "bw_dx7_vfx.hlsl", "VfxPSMain", psTarget, vfxPsBc) ||
        !CompileVfxShaderBytecode(kVfxHlslSource, "bw_dx7_vfx.hlsl", "VfxDistortPSMain", psTarget, distortPsBc) ||
        !CompileVfxShaderBytecode(kVfxPostHlslSource, "bw_dx7_vfx_post.hlsl", "VfxFullscreenVSMain", "vs_4_0", fsVsBc) ||
        !CompileVfxShaderBytecode(kVfxPostHlslSource, "bw_dx7_vfx_post.hlsl", "VfxKawaseDownPSMain", psTarget, kawaseDownBc) ||
        !CompileVfxShaderBytecode(kVfxPostHlslSource, "bw_dx7_vfx_post.hlsl", "VfxKawaseUpPSMain", psTarget, kawaseUpBc) ||
        !CompileVfxShaderBytecode(kVfxPostHlslSource, "bw_dx7_vfx_post.hlsl", "VfxCompositePSMain", psTarget, compBc) ||
        !CompileVfxShaderBytecode(kVfxPostHlslSource, "bw_dx7_vfx_post.hlsl", "VfxBloomAddPSMain", psTarget, bloomAddBc)) {
        return false;
    }

    HRESULT hr = device_->CreateVertexShader(vfxVsBc.data(), vfxVsBc.size(), nullptr, &vfxVs_);
    if (FAILED(hr) || !vfxVs_) return false;

    static constexpr D3D11_INPUT_ELEMENT_DESC kVfxInputElements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT,    0, static_cast<UINT>(offsetof(VfxVertex, pos)),    D3D11_INPUT_PER_VERTEX_DATA, 0u},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT,       0, static_cast<UINT>(offsetof(VfxVertex, uv)),     D3D11_INPUT_PER_VERTEX_DATA, 0u},
        {"COLOR",    0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, static_cast<UINT>(offsetof(VfxVertex, color)),  D3D11_INPUT_PER_VERTEX_DATA, 0u},
        {"TEXCOORD", 1, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, static_cast<UINT>(offsetof(VfxVertex, params)), D3D11_INPUT_PER_VERTEX_DATA, 0u},
    };
    hr = device_->CreateInputLayout(
        kVfxInputElements,
        static_cast<UINT>(sizeof(kVfxInputElements) / sizeof(kVfxInputElements[0])),
        vfxVsBc.data(),
        vfxVsBc.size(),
        &vfxInputLayout_
    );
    if (FAILED(hr) || !vfxInputLayout_) return false;

    hr = device_->CreatePixelShader(vfxPsBc.data(), vfxPsBc.size(), nullptr, &vfxPs_);
    if (FAILED(hr) || !vfxPs_) return false;

    hr = device_->CreatePixelShader(distortPsBc.data(), distortPsBc.size(), nullptr, &distortPs_);
    if (FAILED(hr) || !distortPs_) return false;

    hr = device_->CreateVertexShader(fsVsBc.data(), fsVsBc.size(), nullptr, &fullscreenVs_);
    if (FAILED(hr) || !fullscreenVs_) return false;

    hr = device_->CreatePixelShader(kawaseDownBc.data(), kawaseDownBc.size(), nullptr, &kawaseDownPs_);
    if (FAILED(hr) || !kawaseDownPs_) return false;

    hr = device_->CreatePixelShader(kawaseUpBc.data(), kawaseUpBc.size(), nullptr, &kawaseUpPs_);
    if (FAILED(hr) || !kawaseUpPs_) return false;

    hr = device_->CreatePixelShader(compBc.data(), compBc.size(), nullptr, &compositePs_);
    if (FAILED(hr) || !compositePs_) return false;

    hr = device_->CreatePixelShader(bloomAddBc.data(), bloomAddBc.size(), nullptr, &bloomAddPs_);
    return SUCCEEDED(hr) && bloomAddPs_ != nullptr;
}

bool Dx7VfxPass::CreateStaticResources() {
    D3D11_BUFFER_DESC cbDesc{};
    cbDesc.Usage = D3D11_USAGE_DYNAMIC;
    cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    cbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;

    cbDesc.ByteWidth = sizeof(VfxFrameCb);
    if (FAILED(device_->CreateBuffer(&cbDesc, nullptr, &frameCb_)) || !frameCb_) return false;
    cbDesc.ByteWidth = sizeof(VfxDrawCb);
    if (FAILED(device_->CreateBuffer(&cbDesc, nullptr, &drawCb_)) || !drawCb_) return false;
    cbDesc.ByteWidth = sizeof(VfxPostCb);
    if (FAILED(device_->CreateBuffer(&cbDesc, nullptr, &postCb_)) || !postCb_) return false;

    D3D11_BUFFER_DESC vbDesc{};
    vbDesc.ByteWidth = kVfxInitialVertexCapacity * static_cast<UINT>(sizeof(VfxVertex));
    vbDesc.Usage = D3D11_USAGE_DYNAMIC;
    vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    vbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(device_->CreateBuffer(&vbDesc, nullptr, &vertexBuf_)) || !vertexBuf_) return false;
    vertexBufCapacity_ = kVfxInitialVertexCapacity;
    vertexBufWritePos_ = 0u;

    D3D11_RASTERIZER_DESC rsDesc{};
    rsDesc.FillMode = D3D11_FILL_SOLID;
    rsDesc.CullMode = D3D11_CULL_NONE;
    rsDesc.DepthClipEnable = TRUE;
    if (FAILED(device_->CreateRasterizerState(&rsDesc, &rsNoCull_)) || !rsNoCull_) return false;

    D3D11_DEPTH_STENCIL_DESC dssDesc{};
    dssDesc.DepthEnable = TRUE;
    dssDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dssDesc.DepthFunc = D3D11_COMPARISON_LESS_EQUAL;
    if (FAILED(device_->CreateDepthStencilState(&dssDesc, &dssDepthReadOnly_)) || !dssDepthReadOnly_) return false;

    dssDesc.DepthEnable = FALSE;
    dssDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
    dssDesc.DepthFunc = D3D11_COMPARISON_ALWAYS;
    if (FAILED(device_->CreateDepthStencilState(&dssDesc, &dssDepthDisabled_)) || !dssDepthDisabled_) return false;

    // All MRT blend states use IndependentBlendEnable = FALSE (FL 10_0 safe, identical blend on RT0 + RT1)
    auto makeBlend = [&](
        bool enable,
        D3D11_BLEND srcC,
        D3D11_BLEND dstC,
        D3D11_BLEND srcA,
        D3D11_BLEND dstA,
        UINT8 writeMask,
        ID3D11BlendState** outBs
    ) -> bool {
        D3D11_BLEND_DESC bd{};
        bd.AlphaToCoverageEnable = FALSE;
        bd.IndependentBlendEnable = FALSE;
        bd.RenderTarget[0].BlendEnable = enable ? TRUE : FALSE;
        bd.RenderTarget[0].SrcBlend = srcC;
        bd.RenderTarget[0].DestBlend = dstC;
        bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].SrcBlendAlpha = srcA;
        bd.RenderTarget[0].DestBlendAlpha = dstA;
        bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        bd.RenderTarget[0].RenderTargetWriteMask = writeMask;
        return SUCCEEDED(device_->CreateBlendState(&bd, outBs)) && (*outBs != nullptr);
    };

    if (!makeBlend(true, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_COLOR_WRITE_ENABLE_ALL, &bsAlpha_)) return false;
    if (!makeBlend(true, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_BLEND_ONE, D3D11_BLEND_INV_SRC_ALPHA, D3D11_COLOR_WRITE_ENABLE_ALL, &bsPremulAlpha_)) return false;
    if (!makeBlend(true, D3D11_BLEND_SRC_ALPHA, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_COLOR_WRITE_ENABLE_ALL, &bsAdditive_)) return false;
    if (!makeBlend(true, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_COLOR_WRITE_ENABLE_ALL, &bsDistortAdd_)) return false;
    if (!makeBlend(true, D3D11_BLEND_ONE, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE, &bsBloomAdd_)) return false;
    if (!makeBlend(false, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_BLEND_ONE, D3D11_BLEND_ZERO, D3D11_COLOR_WRITE_ENABLE_ALL, &bsOpaque_)) return false;

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    if (FAILED(device_->CreateSamplerState(&sd, &sampLinearClamp_)) || !sampLinearClamp_) return false;

    sd.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
    if (FAILED(device_->CreateSamplerState(&sd, &sampLinearWrapU_)) || !sampLinearWrapU_) return false;

    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    if (FAILED(device_->CreateSamplerState(&sd, &sampPointClamp_)) || !sampPointClamp_) return false;

    // 1x1 white fallback albedo and 1x1 neutral lightmap (0.5, 0.5, 1.0, 0.0)
    auto create1x1 = [&](uint32_t rgba, ID3D11Texture2D** outTex, ID3D11ShaderResourceView** outSrv) -> bool {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = 1u;
        td.Height = 1u;
        td.MipLevels = 1u;
        td.ArraySize = 1u;
        td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        td.SampleDesc.Count = 1u;
        td.Usage = D3D11_USAGE_IMMUTABLE;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{};
        init.pSysMem = &rgba;
        init.SysMemPitch = 4u;
        if (FAILED(device_->CreateTexture2D(&td, &init, outTex)) || !*outTex) return false;
        if (FAILED(device_->CreateShaderResourceView(*outTex, nullptr, outSrv)) || !*outSrv) return false;
        return true;
    };

    if (!create1x1(0xFFFFFFFFu, &fallbackWhiteTex_, &fallbackWhiteSrv_)) return false;
    // R=128, G=128, B=255, A=0 -> 0x00FF8080 (little-endian RGBA8)
    if (!create1x1(0x00FF8080u, &fallbackLightmapTex_, &fallbackLightmapSrv_)) return false;

    return true;
}

bool Dx7VfxPass::EnsureRenderTargets(uint32_t rtW, uint32_t rtH) {
    if (!device_ || rtW < 2u || rtH < 2u) {
        return false;
    }
    if (targetsWidth_ == rtW && targetsHeight_ == rtH &&
        emissiveRt_.rtv != nullptr && bloom2Rt_.srv != nullptr && distortRt_.rtv != nullptr) {
        return true;
    }

    ReleaseRenderTargets();

    auto createRt = [&](uint32_t w, uint32_t h, DXGI_FORMAT fmt, RenderTargetPair& outRt) -> bool {
        D3D11_TEXTURE2D_DESC td{};
        td.Width = std::max<uint32_t>(2u, w);
        td.Height = std::max<uint32_t>(2u, h);
        td.MipLevels = 1u;
        td.ArraySize = 1u;
        td.Format = fmt;
        td.SampleDesc.Count = 1u;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

        HRESULT hr = device_->CreateTexture2D(&td, nullptr, &outRt.tex);
        if (FAILED(hr) || !outRt.tex) return false;
        hr = device_->CreateRenderTargetView(outRt.tex, nullptr, &outRt.rtv);
        if (FAILED(hr) || !outRt.rtv) return false;
        hr = device_->CreateShaderResourceView(outRt.tex, nullptr, &outRt.srv);
        if (FAILED(hr) || !outRt.srv) return false;
        outRt.width = td.Width;
        outRt.height = td.Height;
        return true;
    };

    const uint32_t w2 = std::max<uint32_t>(2u, rtW >> 1u);
    const uint32_t h2 = std::max<uint32_t>(2u, rtH >> 1u);
    const uint32_t w4 = std::max<uint32_t>(2u, rtW >> 2u);
    const uint32_t h4 = std::max<uint32_t>(2u, rtH >> 2u);
    const uint32_t w8 = std::max<uint32_t>(2u, rtW >> 3u);
    const uint32_t h8 = std::max<uint32_t>(2u, rtH >> 3u);

    if (!createRt(rtW, rtH, DXGI_FORMAT_R16G16B16A16_FLOAT, emissiveRt_) ||
        !createRt(w2, h2, DXGI_FORMAT_R16G16B16A16_FLOAT, bloom2Rt_) ||
        !createRt(w4, h4, DXGI_FORMAT_R16G16B16A16_FLOAT, bloom4Rt_) ||
        !createRt(w8, h8, DXGI_FORMAT_R16G16B16A16_FLOAT, bloom8Rt_) ||
        !createRt(w4, h4, DXGI_FORMAT_R16G16_FLOAT, distortRt_)) {
        ReleaseRenderTargets();
        return false;
    }

    targetsWidth_ = rtW;
    targetsHeight_ = rtH;
    return true;
}

bool Dx7VfxPass::EnsureDepthCopyTarget(uint32_t w, uint32_t h) {
    if (!device_ || w == 0u || h == 0u) {
        return false;
    }
    if (depthCopyTex_ != nullptr && depthCopySrv_ != nullptr && depthCopyW_ == w && depthCopyH_ == h) {
        return true;
    }
    SafeReleaseVfx(depthCopySrv_);
    SafeReleaseVfx(depthCopyTex_);
    depthCopyW_ = 0u;
    depthCopyH_ = 0u;

    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = 1u;
    td.ArraySize = 1u;
    td.Format = DXGI_FORMAT_R32_TYPELESS;
    td.SampleDesc.Count = 1u;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    if (FAILED(device_->CreateTexture2D(&td, nullptr, &depthCopyTex_)) || !depthCopyTex_) {
        return false;
    }

    D3D11_SHADER_RESOURCE_VIEW_DESC sd{};
    sd.Format = DXGI_FORMAT_R32_FLOAT;
    sd.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
    sd.Texture2D.MostDetailedMip = 0u;
    sd.Texture2D.MipLevels = 1u;
    if (FAILED(device_->CreateShaderResourceView(depthCopyTex_, &sd, &depthCopySrv_)) || !depthCopySrv_) {
        SafeReleaseVfx(depthCopyTex_);
        return false;
    }
    depthCopyW_ = w;
    depthCopyH_ = h;
    return true;
}

ID3D11DepthStencilView* Dx7VfxPass::EnsureReadOnlyDepthDsv(ID3D11Texture2D* depthTex) noexcept {
    if (!device_ || !depthTex) {
        return nullptr;
    }
    if (depthTex == cachedReadOnlyDepthTex_) {
        return cachedReadOnlyDsv_;
    }
    SafeReleaseVfx(cachedReadOnlyDsv_);
    cachedReadOnlyDepthTex_ = depthTex;

    D3D11_DEPTH_STENCIL_VIEW_DESC roDesc{};
    roDesc.Format = DXGI_FORMAT_D32_FLOAT;
    roDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
    roDesc.Flags = D3D11_DSV_READ_ONLY_DEPTH;
    roDesc.Texture2D.MipSlice = 0u;
    if (FAILED(device_->CreateDepthStencilView(depthTex, &roDesc, &cachedReadOnlyDsv_)) ||
        !cachedReadOnlyDsv_) {
        SafeReleaseVfx(cachedReadOnlyDsv_);
        return nullptr;
    }
    ++readOnlyDsvCreateCount_;
    return cachedReadOnlyDsv_;
}

void Dx7VfxPass::ReleaseRenderTargets() noexcept {
    emissiveRt_.Release();
    bloom2Rt_.Release();
    bloom4Rt_.Release();
    bloom8Rt_.Release();
    distortRt_.Release();
    SafeReleaseVfx(cachedReadOnlyDsv_);
    cachedReadOnlyDepthTex_ = nullptr;
    SafeReleaseVfx(depthCopySrv_);
    SafeReleaseVfx(depthCopyTex_);
    depthCopyW_ = 0u;
    depthCopyH_ = 0u;
    targetsWidth_ = 0u;
    targetsHeight_ = 0u;
}

// ---------------------------------------------------------------------------
// Asset Catalog & Preset Loading with 500ms Throttled Hot-Reload
// ---------------------------------------------------------------------------

uint64_t Dx7VfxPass::ComputeAssetsFingerprint(
    const std::wstring& baseDir,
    std::vector<std::wstring>& outPresetFiles
) const {
    outPresetFiles.clear();
    uint64_t fp = 14695981039346656037ull;

    const std::wstring catalogPath = JoinPath(baseDir, L"bw_assets\\vfx\\catalog.json");
    WIN32_FILE_ATTRIBUTE_DATA catAttr{};
    if (GetFileAttributesExW(catalogPath.c_str(), GetFileExInfoStandard, &catAttr)) {
        fp = Fnv1a64Update(fp, &catAttr.ftLastWriteTime, sizeof(catAttr.ftLastWriteTime));
        fp = Fnv1a64Update(fp, &catAttr.nFileSizeLow, sizeof(catAttr.nFileSizeLow));
        fp = Fnv1a64Update(fp, &catAttr.nFileSizeHigh, sizeof(catAttr.nFileSizeHigh));
    } else {
        const uint32_t missingTag = 0xDEADBEEFu;
        fp = Fnv1a64Update(fp, &missingTag, sizeof(missingTag));
    }

    const std::wstring presetsDir = JoinPath(baseDir, L"bw_assets\\vfx\\presets");
    const std::wstring pattern = presetsDir + L"\\*.vfx.json";

    struct FileEntry {
        std::wstring fullPath;
        FILETIME mtime{};
        DWORD sizeLo = 0u;
        DWORD sizeHi = 0u;
    };
    std::vector<FileEntry> entries;

    WIN32_FIND_DATAW fd{};
    HANDLE hFind = FindFirstFileW(pattern.c_str(), &fd);
    if (hFind != INVALID_HANDLE_VALUE) {
        do {
            if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) == 0u) {
                FileEntry fe{};
                fe.fullPath = presetsDir + L"\\" + fd.cFileName;
                fe.mtime = fd.ftLastWriteTime;
                fe.sizeLo = fd.nFileSizeLow;
                fe.sizeHi = fd.nFileSizeHigh;
                entries.push_back(std::move(fe));
            }
        } while (FindNextFileW(hFind, &fd));
        FindClose(hFind);
    }

    std::sort(entries.begin(), entries.end(), [](const FileEntry& a, const FileEntry& b) {
        return a.fullPath < b.fullPath;
    });

    outPresetFiles.reserve(entries.size());
    for (const FileEntry& fe : entries) {
        fp = Fnv1a64Update(fp, fe.fullPath.data(), fe.fullPath.size() * sizeof(wchar_t));
        fp = Fnv1a64Update(fp, &fe.mtime, sizeof(fe.mtime));
        fp = Fnv1a64Update(fp, &fe.sizeLo, sizeof(fe.sizeLo));
        fp = Fnv1a64Update(fp, &fe.sizeHi, sizeof(fe.sizeHi));
        outPresetFiles.push_back(fe.fullPath);
    }
    return fp;
}

void Dx7VfxPass::ReloadAssetsLocked(
    const std::wstring& baseDir,
    const std::vector<std::wstring>& presetFiles
) {
    // Reset active simulation instances before swapping preset indices so no particle references
    // a stale presetIndex/layerIdx after hot-reload.
    ResetSimulation();

    catalog_ = VfxCatalogSpec{};
    presets_.clear();
    presetIndexById_.clear();

    const std::wstring catalogPath = JoinPath(baseDir, L"bw_assets\\vfx\\catalog.json");
    std::string catalogText;
    if (ReadFileToString(catalogPath, catalogText)) {
        std::string err;
        VfxCatalogSpec parsedCatalog{};
        if (ParseVfxCatalogJson(catalogText, parsedCatalog, &err)) {
            catalog_ = std::move(parsedCatalog);
        } else {
            BW_LOG_WARN("Dx7VfxPass: failed to parse catalog.json: %s", err.c_str());
        }
    }

    presets_.reserve(presetFiles.size());
    for (const std::wstring& path : presetFiles) {
        std::string text;
        if (!ReadFileToString(path, text)) {
            continue;
        }
        VfxPresetSpec preset{};
        std::string err;
        if (!ParseVfxPresetJson(text, preset, &err)) {
            BW_LOG_WARN("Dx7VfxPass: rejected invalid VFX preset: %s", err.c_str());
            continue;
        }
        const uint32_t idx = static_cast<uint32_t>(presets_.size());
        presetIndexById_[preset.id] = idx;
        presets_.push_back(std::move(preset));
    }

    BW_LOG_INFO(
        "Dx7VfxPass: loaded %zu valid VFX presets and %zu catalog mappings",
        presets_.size(),
        catalog_.mappings.size()
    );
}

bool Dx7VfxPass::EnsureAssetsLoaded(const std::wstring& baseDir) {
    return EnsureAssetsLoadedAt(baseDir, GetTickCount64());
}

bool Dx7VfxPass::EnsureAssetsLoadedAt(const std::wstring& baseDir, uint64_t nowTickMs) {
    const bool baseDirChanged = (baseDir != loadedBaseDir_);
    if (!baseDirChanged && assetsLoadedOnce_ &&
        lastReloadCheckMs_ != 0u && nowTickMs >= lastReloadCheckMs_ &&
        (nowTickMs - lastReloadCheckMs_) < kVfxHotReloadIntervalMs) {
        return !presets_.empty();
    }

    lastReloadCheckMs_ = nowTickMs;
    std::vector<std::wstring> presetFiles;
    const uint64_t fp = ComputeAssetsFingerprint(baseDir, presetFiles);
    if (baseDirChanged || !assetsLoadedOnce_ || fp != lastAssetsFingerprint_) {
        loadedBaseDir_ = baseDir;
        lastAssetsFingerprint_ = fp;
        assetsLoadedOnce_ = true;
        ReloadAssetsLocked(baseDir, presetFiles);
    }
    return !presets_.empty();
}

uint32_t Dx7VfxPass::FindPresetIndex(std::string_view id) const noexcept {
    auto it = presetIndexById_.find(std::string(id));
    if (it == presetIndexById_.end()) {
        return 0xFFFFFFFFu;
    }
    return it->second;
}

const VfxPresetSpec* Dx7VfxPass::FindPreset(std::string_view id) const noexcept {
    const uint32_t idx = FindPresetIndex(id);
    return (idx < presets_.size()) ? &presets_[idx] : nullptr;
}

bool Dx7VfxPass::HasWeatherPresets() const noexcept {
    const VfxPresetSpec* rain = FindPreset("weather_rain");
    if (rain && rain->hasWeatherVolume && rain->weatherVolume.mode == VfxWeatherMode::Rain) {
        return true;
    }
    const VfxPresetSpec* snow = FindPreset("weather_snow");
    if (snow && snow->hasWeatherVolume && snow->weatherVolume.mode == VfxWeatherMode::Snow) {
        return true;
    }
    return false;
}

bool Dx7VfxPass::IsWeatherReady(
    uint32_t weatherType,
    Dx7AssetManager* assetManager,
    const std::wstring& baseDir
) const noexcept {
    if (!IsReady() || !assetManager || !device_) {
        return false;
    }
    TextureLoadOptions opts{};
    opts.srgb = false;
    opts.generateMips = true;

    if (weatherType == dx7_bridge::kWeatherTypeRain) {
        const VfxPresetSpec* preset = FindPreset("weather_rain");
        if (!preset || !preset->hasWeatherVolume ||
            preset->weatherVolume.mode != VfxWeatherMode::Rain) {
            return false;
        }
        const VfxWeatherVolumeSpec& wv = preset->weatherVolume;
        const std::string streakKey = "vfx/textures/" + wv.streakTex;
        if (assetManager->GetOrLoadTexture(device_, baseDir, streakKey, opts) == nullptr) {
            return false;
        }
        if (wv.splashEnabled) {
            const std::string splashKey = "vfx/textures/" + wv.splashTex;
            if (assetManager->GetOrLoadTexture(device_, baseDir, splashKey, opts) == nullptr) {
                return false;
            }
        }
        return true;
    }
    if (weatherType == dx7_bridge::kWeatherTypeSnow) {
        const VfxPresetSpec* preset = FindPreset("weather_snow");
        if (!preset || !preset->hasWeatherVolume ||
            preset->weatherVolume.mode != VfxWeatherMode::Snow) {
            return false;
        }
        const VfxWeatherVolumeSpec& wv = preset->weatherVolume;
        const std::string flakeKey = "vfx/textures/" + wv.flakeTex;
        return assetManager->GetOrLoadTexture(device_, baseDir, flakeKey, opts) != nullptr;
    }
    return false;
}

bool Dx7VfxPass::HasValidExplosionReplacement() const noexcept {
    static constexpr uint32_t kHashEx01 = dx7_bridge::HashVfxClassIdAscii("ex01", 4u);
    static constexpr uint32_t kHashExpPart01 = dx7_bridge::HashVfxClassIdAscii("exppart01", 9u);
    static constexpr uint32_t kHashShellHit = dx7_bridge::HashVfxClassIdAscii("shellhit", 8u);

    bool hasExpPartMapping = false;
    bool expPartLoaded = false;
    bool anyExplosionLoaded = false;

    for (const VfxCatalogEntry& entry : catalog_.mappings) {
        if (entry.isSuppress) {
            continue;
        }
        const bool isExpClass =
            (entry.classIdHash == kHashEx01) ||
            (entry.classIdHash == kHashExpPart01) ||
            (entry.classIdHash == kHashShellHit);
        const VfxPresetSpec* preset = FindPreset(entry.presetId);
        if (entry.classIdHash == kHashExpPart01) {
            hasExpPartMapping = true;
            if (preset != nullptr) {
                expPartLoaded = true;
            }
        }
        if ((isExpClass || (preset != nullptr && preset->category == "explosion")) && preset != nullptr) {
            anyExplosionLoaded = true;
        }
    }

    if (hasExpPartMapping && !expPartLoaded) {
        return false;
    }
    return anyExplosionLoaded;
}

VfxCatalogLookupResult Dx7VfxPass::ResolveCatalogMapping(uint32_t classIdHash, float scale) const noexcept {
    VfxCatalogLookupResult res{};
    if (classIdHash == 0u || !std::isfinite(scale)) {
        return res;
    }

    for (const VfxCatalogEntry& entry : catalog_.mappings) {
        if (entry.classIdHash != classIdHash) {
            continue;
        }
        if (entry.hasSizeRange) {
            // Strict half-open interval [min, max) so adjacent sizeRange endpoints never overlap.
            if (scale < entry.sizeMin || scale >= entry.sizeMax) {
                continue;
            }
        }
        if (entry.isSuppress) {
            // Only suppress redundant retail child layers when the replacement explosion preset loaded validly.
            if (HasValidExplosionReplacement()) {
                res.action = VfxCatalogLookupResult::Action::Suppress;
            }
            return res;
        }
        const VfxPresetSpec* preset = FindPreset(entry.presetId);
        if (!preset) {
            return res;
        }
        res.action = VfxCatalogLookupResult::Action::SpawnPreset;
        res.preset = preset;
        res.scaleMul = entry.scaleMul;
        return res;
    }
    return res;
}

// ---------------------------------------------------------------------------
// Fixed-Pool Deterministic Simulation (Active Pause Freeze + 2-Frame Expiration)
// ---------------------------------------------------------------------------

void Dx7VfxPass::ResetSimulation() noexcept {
    for (auto& p : particles_) p.active = false;
    for (auto& d : distortionRings_) d.active = false;
    for (auto& r : ribbons_) {
        r.active = false;
        r.pointCount = 0u;
        r.ownerInstanceSlot = 0xFFFFFFFFu;
    }
    for (auto& l : lights_) l.active = false;
    for (auto& inst : instances_) inst.active = false;
    std::memset(seenEventKeys_, 0, sizeof(seenEventKeys_));
    seenEventKeyCursor_ = 0u;
    seenEventKeyCount_ = 0u;
    activeParticleCount_ = 0u;
    activeDistortionCount_ = 0u;
    activeRibbonCount_ = 0u;
    activeLightCount_ = 0u;
    activeInstanceCount_ = 0u;
    activeSustainedCount_ = 0u;
    hasLastSimTime_ = false;
    lastSimTimeSec_ = 0.0f;
    simElapsedSec_ = 0.0f;
    activeWeather_ = BwDx7WeatherState{};
}

void Dx7VfxPass::ClearAssetCache() noexcept {
    ResetSimulation();
    ReleaseRenderTargets();
    assetsLoadedOnce_ = false;
    lastReloadCheckMs_ = 0u;
    lastAssetsFingerprint_ = 0u;
    catalog_ = VfxCatalogSpec{};
    presets_.clear();
    presetIndexById_.clear();
}

bool Dx7VfxPass::HasActiveVisuals() const noexcept {
    if ((activeWeather_.weatherType == dx7_bridge::kWeatherTypeRain ||
         activeWeather_.weatherType == dx7_bridge::kWeatherTypeSnow) &&
        activeWeather_.intensity > 0.01f) {
        return true;
    }
    if (activeParticleCount_ > 0u || activeRibbonCount_ > 0u || activeDistortionCount_ > 0u) {
        return true;
    }
    for (const VfxInstance& inst : instances_) {
        if (inst.active && inst.isSustained && inst.hasEndPos &&
            inst.presetIndex < presets_.size() &&
            presets_[inst.presetIndex].primarySegmentLayerIdx < presets_[inst.presetIndex].layers.size()) {
            return true;
        }
    }
    return false;
}

bool Dx7VfxPass::TryInspectActiveParticleForTest(
    size_t activeOrdinal,
    float outPos[3],
    float outVel[3],
    float& outGroundZ,
    uint32_t& outLayerIdx
) const noexcept {
    size_t seen = 0u;
    for (const VfxParticle& p : particles_) {
        if (!p.active) continue;
        if (seen == activeOrdinal) {
            if (outPos) {
                outPos[0] = p.x;
                outPos[1] = p.y;
                outPos[2] = p.z;
            }
            if (outVel) {
                outVel[0] = p.vx;
                outVel[1] = p.vy;
                outVel[2] = p.vz;
            }
            outGroundZ = p.groundZ;
            outLayerIdx = p.layerIdx;
            return true;
        }
        ++seen;
    }
    return false;
}

bool Dx7VfxPass::TryInspectActiveRibbonOwnerForTest(
    size_t activeOrdinal,
    uint32_t& outOwnerSlot
) const noexcept {
    size_t seen = 0u;
    for (const VfxRibbon& r : ribbons_) {
        if (!r.active) continue;
        if (seen == activeOrdinal) {
            outOwnerSlot = r.ownerInstanceSlot;
            return true;
        }
        ++seen;
    }
    return false;
}

bool Dx7VfxPass::HasSeenEventKey(uint64_t eventKey) const noexcept {
    if (eventKey == 0u) {
        return false;
    }
    for (uint32_t i = 0u; i < seenEventKeyCount_; ++i) {
        if (seenEventKeys_[i] == eventKey) {
            return true;
        }
    }
    return false;
}

bool Dx7VfxPass::HasActiveSustainedEmitter(uint64_t emitterKey) const noexcept {
    if (emitterKey == 0u) {
        return false;
    }
    for (const VfxInstance& inst : instances_) {
        if (inst.active && inst.isSustained && inst.key == emitterKey) {
            return true;
        }
    }
    return false;
}

VfxResolveDecision Dx7VfxPass::ResolveBridgeSubmission(
    uint32_t classIdHash,
    float scale,
    uint64_t key,
    bool isSustained,
    const uint64_t* pendingEventKeys,
    size_t pendingEventCount,
    const uint64_t* pendingEmitterKeys,
    size_t pendingEmitterCount
) const noexcept {
    const VfxCatalogLookupResult lookup = ResolveCatalogMapping(classIdHash, scale);
    if (lookup.action == VfxCatalogLookupResult::Action::None) {
        return VfxResolveDecision::Reject;
    }
    if (lookup.action == VfxCatalogLookupResult::Action::Suppress) {
        return VfxResolveDecision::SuppressOnly;
    }
    if (!lookup.preset || FindPresetIndex(lookup.preset->id) >= presets_.size()) {
        return VfxResolveDecision::Reject;
    }

    // Fast path: check cheap rejection and existing/pending membership before running
    // O(N^2) pending deduplication and the 256-instance unstepped scan.
    if (!isSustained) {
        if (key != 0u) {
            if (HasSeenEventKey(key)) {
                return VfxResolveDecision::SuppressOnly;
            }
            if (pendingEventKeys != nullptr && pendingEventCount > 0u) {
                for (size_t i = 0u; i < pendingEventCount; ++i) {
                    if (pendingEventKeys[i] == key) {
                        return VfxResolveDecision::SuppressOnly;
                    }
                }
            }
        }
    } else {
        if (key == 0u) {
            return VfxResolveDecision::Reject;
        }
        if (HasActiveSustainedEmitter(key)) {
            return VfxResolveDecision::AcceptExisting;
        }
        if (pendingEmitterKeys != nullptr && pendingEmitterCount > 0u) {
            for (size_t i = 0u; i < pendingEmitterCount; ++i) {
                if (pendingEmitterKeys[i] == key) {
                    return VfxResolveDecision::AcceptExisting;
                }
            }
        }
        if (activeSustainedCount_ >= kVfxMaxSustainedInstances) {
            return VfxResolveDecision::Reject;
        }
    }

    size_t effectivePendingNewEmitters = 0u;
    if (pendingEmitterKeys != nullptr && pendingEmitterCount > 0u) {
        for (size_t i = 0u; i < pendingEmitterCount; ++i) {
            const uint64_t pk = pendingEmitterKeys[i];
            if (pk == 0u || HasActiveSustainedEmitter(pk)) {
                continue;
            }
            bool dup = false;
            for (size_t j = 0u; j < i; ++j) {
                if (pendingEmitterKeys[j] == pk) {
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                ++effectivePendingNewEmitters;
            }
        }
    }

    if (isSustained &&
        activeSustainedCount_ + effectivePendingNewEmitters >= kVfxMaxSustainedInstances) {
        return VfxResolveDecision::Reject;
    }

    size_t effectivePendingNewEvents = 0u;
    if (pendingEventKeys != nullptr && pendingEventCount > 0u) {
        for (size_t i = 0u; i < pendingEventCount; ++i) {
            const uint64_t pk = pendingEventKeys[i];
            if (pk == 0u) {
                ++effectivePendingNewEvents;
                continue;
            }
            if (HasSeenEventKey(pk)) {
                continue;
            }
            bool dup = false;
            for (size_t j = 0u; j < i; ++j) {
                if (pendingEventKeys[j] == pk) {
                    dup = true;
                    break;
                }
            }
            if (!dup) {
                ++effectivePendingNewEvents;
            }
        }
    }

    size_t unsteppedActiveOneShots = 0u;
    for (const VfxInstance& inst : instances_) {
        if (inst.active && !inst.isSustained && !(inst.age > 0.0f)) {
            ++unsteppedActiveOneShots;
        }
    }
    const size_t nonEvictableUsed =
        activeSustainedCount_ +
        unsteppedActiveOneShots +
        effectivePendingNewEmitters +
        effectivePendingNewEvents;

    if (nonEvictableUsed >= kVfxMaxActiveInstances) {
        return VfxResolveDecision::Reject;
    }
    return VfxResolveDecision::AllocateNew;
}

void Dx7VfxPass::RecordSeenEventKey(uint64_t eventKey) noexcept {
    if (eventKey == 0u) {
        return;
    }
    seenEventKeys_[seenEventKeyCursor_] = eventKey;
    seenEventKeyCursor_ = (seenEventKeyCursor_ + 1u) % kVfxMaxSeenEventKeys;
    if (seenEventKeyCount_ < kVfxMaxSeenEventKeys) {
        ++seenEventKeyCount_;
    }
}

uint32_t Dx7VfxPass::AllocateInstanceSlot(bool isSustained) noexcept {
    if (isSustained && activeSustainedCount_ >= kVfxMaxSustainedInstances) {
        return 0xFFFFFFFFu;
    }
    for (uint32_t i = 0u; i < kVfxMaxActiveInstances; ++i) {
        if (!instances_[i].active) {
            return i;
        }
    }
    // Evict oldest already-stepped (age > 0) one-shot instance if pool is saturated.
    // Unstepped (age == 0) one-shots have not emitted their t=0 burst yet and stay protected.
    uint32_t oldestIdx = 0xFFFFFFFFu;
    float oldestAge = 0.0f;
    for (uint32_t i = 0u; i < kVfxMaxActiveInstances; ++i) {
        if (!instances_[i].isSustained && instances_[i].age > oldestAge) {
            oldestAge = instances_[i].age;
            oldestIdx = i;
        }
    }
    if (oldestIdx != 0xFFFFFFFFu) {
        VfxInstance& evicted = instances_[oldestIdx];
        for (uint32_t li = 0u; li < evicted.layerCount && li < kVfxMaxLayersPerPreset; ++li) {
            const uint32_t rSlot = evicted.layers[li].ribbonSlot;
            if (rSlot < kVfxMaxRibbons && ribbons_[rSlot].ownerInstanceSlot == oldestIdx) {
                ribbons_[rSlot].ownerInstanceSlot = 0xFFFFFFFFu;
            }
            evicted.layers[li].ribbonSlot = 0xFFFFFFFFu;
        }
        evicted.active = false;
        if (activeInstanceCount_ > 0u) --activeInstanceCount_;
        return oldestIdx;
    }
    return 0xFFFFFFFFu;
}

uint32_t Dx7VfxPass::AllocateRibbonSlot() noexcept {
    for (uint32_t i = 0u; i < kVfxMaxRibbons; ++i) {
        if (!ribbons_[i].active) {
            return i;
        }
    }
    return 0xFFFFFFFFu;
}

void Dx7VfxPass::IngestFrameInputs(
    const std::vector<BwDx7VfxEvent>& events,
    const std::vector<BwDx7VfxEmitter>& emitters,
    bool advanceMissedFrames
) {
    for (VfxInstance& inst : instances_) {
        if (inst.active && inst.isSustained) {
            inst.seenThisFrame = false;
        }
    }

    // 1. Ingest one-shot events (deduplicated by eventKey = fxPtr ^ startTime).
    for (const BwDx7VfxEvent& evt : events) {
        if (evt.eventKey != 0u && HasSeenEventKey(evt.eventKey)) {
            continue;
        }
        const VfxCatalogLookupResult lookup = ResolveCatalogMapping(evt.classIdHash, evt.scale);
        if (lookup.action != VfxCatalogLookupResult::Action::SpawnPreset || !lookup.preset) {
            // Do not record Action::Suppress (ExpSmoke01, ExplosionJunk) or Action::None
            // events into seenEventKeys_, so they cannot evict live Ex01 dedup keys.
            continue;
        }

        const uint32_t presetIndex = FindPresetIndex(lookup.preset->id);
        if (presetIndex >= presets_.size()) {
            continue;
        }
        const uint32_t slot = AllocateInstanceSlot(/*isSustained=*/false);
        if (slot == 0xFFFFFFFFu) {
            continue;
        }

        if (evt.eventKey != 0u) {
            RecordSeenEventKey(evt.eventKey);
        }

        VfxInstance& inst = instances_[slot];
        inst = VfxInstance{};
        inst.active = true;
        inst.isSustained = false;
        inst.seenThisFrame = true;
        inst.key = evt.eventKey;
        inst.presetIndex = presetIndex;
        inst.seed = FoldVfxKeyToSeed32(evt.eventKey ^ (static_cast<uint64_t>(evt.classIdHash) << 32u));
        inst.age = 0.0f;
        inst.duration = lookup.preset->duration;
        inst.scale = evt.scale * lookup.scaleMul * lookup.preset->defaultScale;
        inst.origin[0] = evt.origin[0];
        inst.origin[1] = evt.origin[1];
        inst.origin[2] = evt.origin[2];
        if ((evt.flags & dx7_bridge::kVfxFlagHasForward) != 0u) {
            Vec3Normalize(evt.forward, inst.forward);
        } else {
            inst.forward[0] = 0.0f;
            inst.forward[1] = 0.0f;
            inst.forward[2] = 1.0f;
        }
        if ((evt.flags & dx7_bridge::kVfxFlagHasColorRgb) != 0u && evt.colorRgb != 0u) {
            inst.hasTint = true;
            UnpackRgb24(evt.colorRgb, inst.tint);
        } else {
            inst.tint[0] = 1.0f;
            inst.tint[1] = 1.0f;
            inst.tint[2] = 1.0f;
        }
        inst.layerCount = static_cast<uint32_t>(
            std::min<size_t>(lookup.preset->layers.size(), kVfxMaxLayersPerPreset)
        );
        for (uint32_t li = 0u; li < inst.layerCount; ++li) {
            inst.layers[li] = VfxLayerRuntime{};
            if (lookup.preset->layers[li].type == VfxLayerType::Ribbon) {
                const uint32_t rSlot = AllocateRibbonSlot();
                if (rSlot != 0xFFFFFFFFu) {
                    VfxRibbon& rib = ribbons_[rSlot];
                    rib.active = true;
                    rib.presetIndex = presetIndex;
                    rib.layerIdx = li;
                    rib.ownerInstanceSlot = slot;
                    rib.pointCount = 0u;
                    rib.tint[0] = inst.tint[0];
                    rib.tint[1] = inst.tint[1];
                    rib.tint[2] = inst.tint[2];
                    inst.layers[li].ribbonSlot = rSlot;
                    ++activeRibbonCount_;
                }
            }
        }
        ++activeInstanceCount_;
    }

    // 2. Ingest sustained per-frame emitters (keyed by emitterKey = fxPtr).
    for (const BwDx7VfxEmitter& em : emitters) {
        uint32_t existingSlot = 0xFFFFFFFFu;
        for (uint32_t i = 0u; i < kVfxMaxActiveInstances; ++i) {
            if (instances_[i].active && instances_[i].isSustained && instances_[i].key == em.emitterKey) {
                existingSlot = i;
                break;
            }
        }

        if (existingSlot != 0xFFFFFFFFu) {
            VfxInstance& inst = instances_[existingSlot];
            inst.seenThisFrame = true;
            inst.missedFrames = 0u;
            inst.origin[0] = em.origin[0];
            inst.origin[1] = em.origin[1];
            inst.origin[2] = em.origin[2];
            inst.hasEndPos = ((em.flags & dx7_bridge::kVfxFlagHasEndPos) != 0u);
            if (inst.hasEndPos) {
                inst.endPos[0] = em.endPos[0];
                inst.endPos[1] = em.endPos[1];
                inst.endPos[2] = em.endPos[2];
            }
            if ((em.flags & dx7_bridge::kVfxFlagHasForward) != 0u) {
                Vec3Normalize(em.forward, inst.forward);
            }
            const VfxCatalogLookupResult lookup = ResolveCatalogMapping(em.classIdHash, em.scale);
            if (lookup.action == VfxCatalogLookupResult::Action::SpawnPreset && lookup.preset) {
                inst.scale = em.scale * lookup.scaleMul * lookup.preset->defaultScale;
            }
            if ((em.flags & dx7_bridge::kVfxFlagHasColorRgb) != 0u && em.colorRgb != 0u) {
                inst.hasTint = true;
                UnpackRgb24(em.colorRgb, inst.tint);
            }
            continue;
        }

        const VfxCatalogLookupResult lookup = ResolveCatalogMapping(em.classIdHash, em.scale);
        if (lookup.action != VfxCatalogLookupResult::Action::SpawnPreset || !lookup.preset) {
            continue;
        }
        const uint32_t presetIndex = FindPresetIndex(lookup.preset->id);
        if (presetIndex >= presets_.size()) {
            continue;
        }
        const uint32_t slot = AllocateInstanceSlot(/*isSustained=*/true);
        if (slot == 0xFFFFFFFFu) {
            continue;
        }

        VfxInstance& inst = instances_[slot];
        inst = VfxInstance{};
        inst.active = true;
        inst.isSustained = true;
        inst.seenThisFrame = true;
        inst.missedFrames = 0u;
        inst.key = em.emitterKey;
        inst.presetIndex = presetIndex;
        inst.seed = FoldVfxKeyToSeed32(em.emitterKey ^ (static_cast<uint64_t>(em.classIdHash) << 32u));
        inst.age = 0.0f;
        inst.duration = lookup.preset->duration;
        inst.scale = em.scale * lookup.scaleMul * lookup.preset->defaultScale;
        inst.origin[0] = em.origin[0];
        inst.origin[1] = em.origin[1];
        inst.origin[2] = em.origin[2];
        inst.hasEndPos = ((em.flags & dx7_bridge::kVfxFlagHasEndPos) != 0u);
        inst.endPos[0] = em.endPos[0];
        inst.endPos[1] = em.endPos[1];
        inst.endPos[2] = em.endPos[2];
        if ((em.flags & dx7_bridge::kVfxFlagHasForward) != 0u) {
            Vec3Normalize(em.forward, inst.forward);
        } else {
            inst.forward[0] = 0.0f;
            inst.forward[1] = 0.0f;
            inst.forward[2] = 1.0f;
        }
        if ((em.flags & dx7_bridge::kVfxFlagHasColorRgb) != 0u && em.colorRgb != 0u) {
            inst.hasTint = true;
            UnpackRgb24(em.colorRgb, inst.tint);
        } else {
            inst.tint[0] = 1.0f;
            inst.tint[1] = 1.0f;
            inst.tint[2] = 1.0f;
        }
        inst.layerCount = static_cast<uint32_t>(
            std::min<size_t>(lookup.preset->layers.size(), kVfxMaxLayersPerPreset)
        );
        for (uint32_t li = 0u; li < inst.layerCount; ++li) {
            inst.layers[li] = VfxLayerRuntime{};
            if (lookup.preset->layers[li].type == VfxLayerType::Ribbon) {
                const uint32_t rSlot = AllocateRibbonSlot();
                if (rSlot != 0xFFFFFFFFu) {
                    VfxRibbon& rib = ribbons_[rSlot];
                    rib.active = true;
                    rib.presetIndex = presetIndex;
                    rib.layerIdx = li;
                    rib.ownerInstanceSlot = slot;
                    rib.pointCount = 0u;
                    rib.tint[0] = inst.tint[0];
                    rib.tint[1] = inst.tint[1];
                    rib.tint[2] = inst.tint[2];
                    inst.layers[li].ribbonSlot = rSlot;
                    ++activeRibbonCount_;
                }
            }
        }
        ++activeInstanceCount_;
        ++activeSustainedCount_;
    }

    // 3. Expire sustained emitters after missing 2 Mission frames (FoW + destruction safe).
    if (advanceMissedFrames) {
        for (uint32_t i = 0u; i < kVfxMaxActiveInstances; ++i) {
            VfxInstance& inst = instances_[i];
            if (!inst.active || !inst.isSustained || inst.seenThisFrame) {
                continue;
            }
            ++inst.missedFrames;
            if (inst.missedFrames >= kVfxEmitterExpireMissedFrames) {
                for (uint32_t li = 0u; li < inst.layerCount; ++li) {
                    const uint32_t rSlot = inst.layers[li].ribbonSlot;
                    if (rSlot < kVfxMaxRibbons && ribbons_[rSlot].ownerInstanceSlot == i) {
                        ribbons_[rSlot].ownerInstanceSlot = 0xFFFFFFFFu;
                    }
                }
                inst.active = false;
                if (activeInstanceCount_ > 0u) --activeInstanceCount_;
                if (activeSustainedCount_ > 0u) --activeSustainedCount_;
            }
        }
    }
}

void Dx7VfxPass::SpawnLayerParticle(
    VfxInstance& inst,
    const VfxPresetSpec& preset,
    uint32_t layerIdx,
    const float /*windVec*/[3]
) noexcept {
    if (layerIdx >= preset.layers.size() || layerIdx >= kVfxMaxLayersPerPreset) {
        return;
    }
    const VfxLayerSpec& layer = preset.layers[layerIdx];
    VfxLayerRuntime& tr = inst.layers[layerIdx];
    const uint32_t partIdx = tr.spawnIndex++;
    VfxSplitMix32 rng(HashVfxSeed(inst.seed, layerIdx, partIdx));

    const float sc = inst.scale;
    const float rad = layer.radius.Sample(rng) * sc;
    const float zOff = layer.zOffset * sc;
    const float defaultUp[3] = {0.0f, 0.0f, 1.0f};
    float dir[3]{};
    SampleSpawnDirection(
        layer.shape,
        layer.coneAngleDeg,
        layer.alignToForward ? inst.forward : defaultUp,
        rng,
        dir
    );

    float ox = inst.origin[0];
    float oy = inst.origin[1];
    float oz = inst.origin[2] + zOff;
    if (layer.shape == VfxSpawnShape::Disk || layer.shape == VfxSpawnShape::Ring) {
        const float phi = rng.NextFloat01() * kVfxTwoPi;
        const float rr = (layer.shape == VfxSpawnShape::Ring)
            ? rad
            : (rad * std::sqrt(rng.NextFloat01()));
        ox += std::cos(phi) * rr;
        oy += std::sin(phi) * rr;
    } else if (rad > 0.0f) {
        ox += dir[0] * rad;
        oy += dir[1] * rad;
        oz += std::max(0.0f, dir[2]) * rad;
    }

    const float spd = layer.speed.Sample(rng) * sc;
    const float life = std::max(0.02f, layer.life.Sample(rng));
    const float size = layer.size.Sample(rng) * sc;
    const float rotDeg = layer.rotationDeg.Sample(rng);
    const float angVelDeg = layer.angularVelDeg.Sample(rng);
    const float frameStart = layer.frameStart.Sample(rng);
    const float seedPhase = rng.NextFloat01() * 100.0f;
    // Terrain-relative ground plane from emitter origin Z (supports negative valleys & positive hills).
    const float groundZ = (zOff >= 0.05f) ? (inst.origin[2] + 0.04f) : (inst.origin[2] - 1.30f);

    if (layer.type == VfxLayerType::DynamicLight) {
        for (VfxDynamicLightInst& l : lights_) {
            if (!l.active) {
                l.active = true;
                l.presetIndex = inst.presetIndex;
                l.layerIdx = layerIdx;
                l.x = ox;
                l.y = oy;
                l.z = oz;
                l.age = 0.0f;
                l.life = life;
                l.scale = sc;
                l.tint[0] = inst.tint[0];
                l.tint[1] = inst.tint[1];
                l.tint[2] = inst.tint[2];
                ++activeLightCount_;
                return;
            }
        }
        return;
    }

    if (layer.type == VfxLayerType::DistortionRing || layer.blend == VfxBlendMode::Distortion) {
        for (VfxParticle& p : distortionRings_) {
            if (!p.active) {
                p.active = true;
                p.presetIndex = inst.presetIndex;
                p.layerIdx = layerIdx;
                p.x = ox;
                p.y = oy;
                p.z = oz;
                p.vx = dir[0] * spd;
                p.vy = dir[1] * spd;
                p.vz = dir[2] * spd;
                p.age = 0.0f;
                p.life = life;
                p.baseSize = size;
                p.rot = rotDeg * kVfxDegToRad;
                p.angVel = angVelDeg * kVfxDegToRad;
                p.frameStart = frameStart;
                p.seedPhase = seedPhase;
                p.groundZ = groundZ;
                p.tint[0] = inst.tint[0];
                p.tint[1] = inst.tint[1];
                p.tint[2] = inst.tint[2];
                p.isSegment = false;
                ++activeDistortionCount_;
                return;
            }
        }
        return;
    }

    for (VfxParticle& p : particles_) {
        if (!p.active) {
            p.active = true;
            p.presetIndex = inst.presetIndex;
            p.layerIdx = layerIdx;
            p.x = ox;
            p.y = oy;
            p.z = oz;
            p.vx = dir[0] * spd;
            p.vy = dir[1] * spd;
            p.vz = dir[2] * spd;
            p.age = 0.0f;
            p.life = life;
            p.baseSize = size;
            p.rot = rotDeg * kVfxDegToRad;
            p.angVel = angVelDeg * kVfxDegToRad;
            p.frameStart = frameStart;
            p.seedPhase = seedPhase;
            p.groundZ = groundZ;
            p.tint[0] = inst.tint[0];
            p.tint[1] = inst.tint[1];
            p.tint[2] = inst.tint[2];
            p.isSegment = false;
            ++activeParticleCount_;
            return;
        }
    }
}

void Dx7VfxPass::StepSimulationSubstep(float dt, float windStrength) noexcept {
    if (dt <= 0.0f || !std::isfinite(dt)) {
        return;
    }
    const float clampedWind = std::isfinite(windStrength) ? std::clamp(windStrength, 0.0f, 2.0f) : 0.35f;
    const float windVec[3] = {clampedWind * 5.2f, clampedWind * 1.6f, 0.0f};

    // 1. Spawn from active instances
    for (uint32_t ii = 0u; ii < kVfxMaxActiveInstances; ++ii) {
        VfxInstance& inst = instances_[ii];
        if (!inst.active || inst.presetIndex >= presets_.size()) {
            continue;
        }
        const VfxPresetSpec& preset = presets_[inst.presetIndex];

        for (uint32_t li = 0u; li < inst.layerCount && li < preset.layers.size(); ++li) {
            const VfxLayerSpec& layer = preset.layers[li];
            if (!layer.enabled) {
                continue;
            }
            if (inst.age < layer.delay) {
                continue;
            }
            const float localT = inst.age - layer.delay;
            VfxLayerRuntime& tr = inst.layers[li];

            if (layer.type == VfxLayerType::Ribbon) {
                const bool withinDur = inst.isSustained || preset.looping || (localT <= layer.duration);
                if (withinDur && tr.ribbonSlot < kVfxMaxRibbons && ribbons_[tr.ribbonSlot].active) {
                    VfxRibbon& rib = ribbons_[tr.ribbonSlot];
                    const float px = inst.origin[0];
                    const float py = inst.origin[1];
                    const float pz = inst.origin[2] + layer.zOffset * inst.scale;
                    const float minDist = std::max(0.15f, layer.minSegmentDist * inst.scale);
                    bool shouldPush = (rib.pointCount == 0u);
                    if (!shouldPush) {
                        const VfxRibbonPoint& last = rib.points[rib.pointCount - 1u];
                        const float dx = px - last.x;
                        const float dy = py - last.y;
                        const float dz = pz - last.z;
                        if ((dx * dx + dy * dy + dz * dz) >= (minDist * minDist)) {
                            shouldPush = true;
                        }
                    }
                    if (shouldPush) {
                        if (rib.pointCount >= kVfxMaxRibbonPoints) {
                            std::memmove(
                                &rib.points[0],
                                &rib.points[1],
                                (kVfxMaxRibbonPoints - 1u) * sizeof(VfxRibbonPoint)
                            );
                            rib.pointCount = kVfxMaxRibbonPoints - 1u;
                        }
                        VfxSplitMix32 rngLife(HashVfxSeed(inst.seed, li, tr.spawnIndex++));
                        VfxSplitMix32 rngSize(HashVfxSeed(inst.seed, li, tr.spawnIndex + 7u));
                        VfxRibbonPoint& pt = rib.points[rib.pointCount++];
                        pt.x = px;
                        pt.y = py;
                        pt.z = pz;
                        pt.vx = windVec[0] * layer.windFactor;
                        pt.vy = windVec[1] * layer.windFactor;
                        pt.vz = layer.buoyancy;
                        pt.age = 0.0f;
                        pt.life = std::max(0.05f, layer.life.Sample(rngLife));
                        pt.baseSize = layer.size.Sample(rngSize) * inst.scale;
                    }
                }
                continue;
            }

            // Live TracerAmmo segment emitters render only their primary bolt layer directly in Execute();
            // secondary SparkStreak layers (e.g. tracer_unborn plasma_sparks) still spawn trailing particles.
            if (inst.isSustained && inst.hasEndPos && li == preset.primarySegmentLayerIdx) {
                continue;
            }

            if (!tr.burstDone && layer.hasBurstCount) {
                tr.burstDone = true;
                VfxSplitMix32 rng(HashVfxSeed(inst.seed, li, 0u));
                const int cnt = static_cast<int>(std::lround(layer.burstCount.Sample(rng)));
                for (int k = 0; k < cnt; ++k) {
                    SpawnLayerParticle(inst, preset, li, windVec);
                }
            }

            if (layer.spawnRate > 0.0f && (inst.isSustained || localT <= layer.duration)) {
                tr.spawnAccum += layer.spawnRate * dt;
                while (tr.spawnAccum >= 1.0f) {
                    tr.spawnAccum -= 1.0f;
                    SpawnLayerParticle(inst, preset, li, windVec);
                }
            }
        }

        inst.age += dt;
        if (!inst.isSustained && inst.age > inst.duration) {
            for (uint32_t li = 0u; li < inst.layerCount; ++li) {
                const uint32_t rSlot = inst.layers[li].ribbonSlot;
                if (rSlot < kVfxMaxRibbons && ribbons_[rSlot].ownerInstanceSlot == ii) {
                    ribbons_[rSlot].ownerInstanceSlot = 0xFFFFFFFFu;
                }
            }
            inst.active = false;
            if (activeInstanceCount_ > 0u) --activeInstanceCount_;
        }
    }

    // 2. Integrate particle pool & distortion ring pool
    auto integratePool = [&](std::vector<VfxParticle>& pool, size_t& activeCount) noexcept {
        size_t count = 0u;
        for (VfxParticle& p : pool) {
            if (!p.active) continue;
            p.age += dt;
            if (p.age >= p.life || p.presetIndex >= presets_.size()) {
                p.active = false;
                continue;
            }
            const VfxPresetSpec& preset = presets_[p.presetIndex];
            if (p.layerIdx >= preset.layers.size()) {
                p.active = false;
                continue;
            }
            const VfxLayerSpec& layer = preset.layers[p.layerIdx];

            const float ax = (windVec[0] - p.vx) * layer.windFactor * 0.65f +
                             std::sin(simElapsedSec_ * layer.turbulenceFreq + p.seedPhase) * layer.turbulenceAmp;
            const float ay = (windVec[1] - p.vy) * layer.windFactor * 0.65f +
                             std::cos(simElapsedSec_ * layer.turbulenceFreq * 1.13f + p.seedPhase * 1.3f) * layer.turbulenceAmp;
            const float az = layer.gravity + layer.buoyancy;

            p.vx += ax * dt;
            p.vy += ay * dt;
            p.vz += az * dt;

            if (layer.drag > 0.0f) {
                const float damp = std::exp(-layer.drag * dt);
                p.vx *= damp;
                p.vy *= damp;
                p.vz *= damp;
            }

            p.x += p.vx * dt;
            p.y += p.vy * dt;
            p.z += p.vz * dt;
            p.rot += p.angVel * dt;

            if (p.z < p.groundZ) {
                if (layer.killBelowGround) {
                    p.active = false;
                    continue;
                }
                if (layer.terrainBounce > 0.0f) {
                    if (p.vz < -0.25f) {
                        p.z = p.groundZ;
                        p.vz = -p.vz * layer.terrainBounce;
                        p.vx *= layer.bounceDamping;
                        p.vy *= layer.bounceDamping;
                    } else if (layer.type == VfxLayerType::SparkStreak) {
                        p.z = p.groundZ;
                        p.vz = 0.0f;
                        p.vx *= 0.85f;
                        p.vy *= 0.85f;
                    }
                }
            }
            ++count;
        }
        activeCount = count;
    };

    integratePool(particles_, activeParticleCount_);
    integratePool(distortionRings_, activeDistortionCount_);

    // 3. Integrate ribbons
    size_t ribCount = 0u;
    for (VfxRibbon& rib : ribbons_) {
        if (!rib.active) continue;
        uint32_t write = 0u;
        for (uint32_t i = 0u; i < rib.pointCount; ++i) {
            VfxRibbonPoint& pt = rib.points[i];
            pt.age += dt;
            if (pt.age >= pt.life) {
                continue;
            }
            pt.x += pt.vx * dt;
            pt.y += pt.vy * dt;
            pt.z += pt.vz * dt;
            if (write != i) {
                rib.points[write] = pt;
            }
            ++write;
        }
        rib.pointCount = write;
        if (rib.pointCount == 0u && rib.ownerInstanceSlot == 0xFFFFFFFFu) {
            rib.active = false;
            continue;
        }
        ++ribCount;
    }
    activeRibbonCount_ = ribCount;

    // 4. Integrate dynamic lights
    size_t lightCount = 0u;
    for (VfxDynamicLightInst& l : lights_) {
        if (!l.active) continue;
        l.age += dt;
        if (l.age >= l.life || l.presetIndex >= presets_.size()) {
            l.active = false;
            continue;
        }
        ++lightCount;
    }
    activeLightCount_ = lightCount;

    simElapsedSec_ += dt;
}

void Dx7VfxPass::StepSimulation(float simDeltaSec, float windStrength) {
    if (!std::isfinite(simDeltaSec) || simDeltaSec <= 0.0f) {
        return;
    }
    const float clamped = std::clamp(simDeltaSec, 0.0f, 0.05f);
    if (clamped > 0.025f) {
        const float half = clamped * 0.5f;
        StepSimulationSubstep(half, windStrength);
        StepSimulationSubstep(half, windStrength);
    } else {
        StepSimulationSubstep(clamped, windStrength);
    }
}

void Dx7VfxPass::GatherActiveDynamicLights(std::vector<BwDx7DynamicLight>& outLights) const {
    outLights.clear();
    if (activeLightCount_ == 0u) {
        return;
    }
    outLights.reserve(activeLightCount_);
    for (uint32_t i = 0u; i < kVfxMaxActiveLights; ++i) {
        const VfxDynamicLightInst& l = lights_[i];
        if (!l.active || l.presetIndex >= presets_.size()) {
            continue;
        }
        const VfxPresetSpec& preset = presets_[l.presetIndex];
        if (l.layerIdx >= preset.layers.size()) {
            continue;
        }
        const VfxLayerSpec& layer = preset.layers[l.layerIdx];
        const float u = std::clamp(l.age / std::max(l.life, 1.0e-4f), 0.0f, 1.0f);
        const float intensity = layer.intensityOverLife.Eval(u, 1.0f);
        const float radius = layer.radiusOverLife.Eval(u, 10.0f) * l.scale;
        if (!std::isfinite(intensity) || intensity <= 0.005f ||
            !std::isfinite(radius) || radius <= 0.1f) {
            continue;
        }
        static constexpr float kDefaultLightColor[3] = {1.0f, 0.7f, 0.3f};
        float col[3]{};
        layer.colorOverLife.Eval(u, kDefaultLightColor, col);

        BwDx7DynamicLight dl{};
        dl.type = dx7_bridge::kDynamicLightTypePoint;
        dl.sourceId = 0x56465800u | (i & 0xFFu); // "VFX\0"
        dl.pos[0] = l.x;
        dl.pos[1] = l.y;
        dl.pos[2] = l.z;
        dl.radius = radius;
        dl.color[0] = std::max(0.0f, col[0] * l.tint[0]);
        dl.color[1] = std::max(0.0f, col[1] * l.tint[1]);
        dl.color[2] = std::max(0.0f, col[2] * l.tint[2]);
        dl.intensity = intensity;
        dl.flags = 0u;
        outLights.push_back(dl);
    }
}

void Dx7VfxPass::SetActiveWeatherState(const BwDx7WeatherState* weatherState) noexcept {
    if (weatherState != nullptr &&
        (weatherState->weatherType == dx7_bridge::kWeatherTypeRain ||
         weatherState->weatherType == dx7_bridge::kWeatherTypeSnow) &&
        std::isfinite(weatherState->intensity) &&
        weatherState->intensity > 0.01f) {
        activeWeather_ = *weatherState;
        activeWeather_.intensity = std::clamp(activeWeather_.intensity, 0.0f, 1.5f);
    } else {
        activeWeather_ = BwDx7WeatherState{};
    }
}

void Dx7VfxPass::PrepareFrame(
    const std::wstring& baseDir,
    float simTimeSec,
    const std::vector<BwDx7VfxEvent>& events,
    const std::vector<BwDx7VfxEmitter>& emitters,
    std::vector<BwDx7DynamicLight>& outDynamicLights,
    float windStrength,
    const BwDx7WeatherState* weatherState
) {
    outDynamicLights.clear();
    (void)EnsureAssetsLoaded(baseDir);

    float simDeltaSec = 0.0f;
    if (std::isfinite(simTimeSec)) {
        if (!hasLastSimTime_) {
            hasLastSimTime_ = true;
            lastSimTimeSec_ = simTimeSec;
            simDeltaSec = 0.0f;
        } else if (simTimeSec < lastSimTimeSec_) {
            // Mission restart / save-load rewound simulation clock.
            ResetSimulation();
            hasLastSimTime_ = true;
            lastSimTimeSec_ = simTimeSec;
            simDeltaSec = 0.0f;
        } else {
            const float rawDt = simTimeSec - lastSimTimeSec_;
            lastSimTimeSec_ = simTimeSec;
            simDeltaSec = (rawDt > 0.0f) ? std::clamp(rawDt, 0.0f, 0.05f) : 0.0f;
        }
    }

    weatherWindStrength_ = std::isfinite(windStrength) ? std::clamp(windStrength, 0.0f, 2.0f) : 0.35f;
    SetActiveWeatherState(weatherState);

    // Active Pause freeze: when simDeltaSec == 0.0f, freeze emitter expiration and particle/ribbon/light simulation.
    IngestFrameInputs(events, emitters, /*advanceMissedFrames=*/(simDeltaSec > 0.0f));
    if (simDeltaSec > 0.0f) {
        StepSimulation(simDeltaSec, weatherWindStrength_);
    }
    GatherActiveDynamicLights(outDynamicLights);
    stats_.activeDynamicLightsExported += outDynamicLights.size();
}

// ---------------------------------------------------------------------------
// GPU Texture & Vertex Upload Helpers
// ---------------------------------------------------------------------------

ID3D11ShaderResourceView* Dx7VfxPass::ResolveVfxTexture(
    const VfxFrameInput& input,
    const std::string& texStem,
    bool isLightmap
) noexcept {
    if (!texStem.empty() && input.assetManager != nullptr && device_ != nullptr) {
        TextureLoadOptions opts{};
        opts.srgb = false;
        opts.generateMips = true;
        opts.weightMipsByAlpha = !isLightmap;
        const std::string key = "vfx/textures/" + texStem;
        ID3D11ShaderResourceView* srv = input.assetManager->GetOrLoadTexture(
            device_,
            input.assetBaseDir,
            key,
            opts
        );
        if (srv != nullptr) {
            return srv;
        }
    }
    return isLightmap ? fallbackLightmapSrv_ : fallbackWhiteSrv_;
}

bool Dx7VfxPass::UploadVertices(
    ID3D11DeviceContext* ctx,
    const VfxVertex* verts,
    uint32_t vertCount,
    uint32_t& outStartVertex
) noexcept {
    if (!ctx || !verts || vertCount == 0u || !vertexBuf_) {
        return false;
    }
    if (vertCount > vertexBufCapacity_) {
        const uint32_t newCap = std::max(vertCount, vertexBufCapacity_ * 2u);
        D3D11_BUFFER_DESC vbDesc{};
        vbDesc.ByteWidth = newCap * static_cast<UINT>(sizeof(VfxVertex));
        vbDesc.Usage = D3D11_USAGE_DYNAMIC;
        vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        vbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
        ID3D11Buffer* newBuf = nullptr;
        if (FAILED(device_->CreateBuffer(&vbDesc, nullptr, &newBuf)) || !newBuf) {
            return false;
        }
        SafeReleaseVfx(vertexBuf_);
        vertexBuf_ = newBuf;
        vertexBufCapacity_ = newCap;
        vertexBufWritePos_ = 0u;
    }

    D3D11_MAP mapType = D3D11_MAP_WRITE_NO_OVERWRITE;
    if (vertexBufWritePos_ + vertCount > vertexBufCapacity_ || vertexBufWritePos_ == 0u) {
        mapType = D3D11_MAP_WRITE_DISCARD;
        vertexBufWritePos_ = 0u;
    }

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(ctx->Map(vertexBuf_, 0u, mapType, 0u, &mapped)) || !mapped.pData) {
        return false;
    }
    std::memcpy(
        static_cast<uint8_t*>(mapped.pData) + static_cast<size_t>(vertexBufWritePos_) * sizeof(VfxVertex),
        verts,
        static_cast<size_t>(vertCount) * sizeof(VfxVertex)
    );
    ctx->Unmap(vertexBuf_, 0u);
    outStartVertex = vertexBufWritePos_;
    vertexBufWritePos_ += vertCount;
    return true;
}

// ---------------------------------------------------------------------------
// Post-Grass / Pre-FXAA D3D11 Execution (Soft Particles + MRT Bloom + Heat Haze)
// ---------------------------------------------------------------------------

bool Dx7VfxPass::Execute(const VfxFrameInput& input) {
    if (!IsReady() || !input.context || !input.targetRtv ||
        input.rtWidth < 2u || input.rtHeight < 2u) {
        return false;
    }
    if (!HasActiveVisuals()) {
        return false;
    }

    const bool wantWeather =
        input.enableWeather &&
        (activeWeather_.weatherType == dx7_bridge::kWeatherTypeRain ||
         activeWeather_.weatherType == dx7_bridge::kWeatherTypeSnow) &&
        activeWeather_.intensity > 0.01f;
    const bool hasRegularVisuals =
        activeParticleCount_ > 0u || activeRibbonCount_ > 0u || activeDistortionCount_ > 0u;
    bool hasDirectSegmentVisual = false;
    if (!hasRegularVisuals && !wantWeather) {
        for (const VfxInstance& inst : instances_) {
            if (inst.active && inst.isSustained && inst.hasEndPos &&
                inst.presetIndex < presets_.size() &&
                presets_[inst.presetIndex].primarySegmentLayerIdx < presets_[inst.presetIndex].layers.size()) {
                hasDirectSegmentVisual = true;
                break;
            }
        }
        if (!hasDirectSegmentVisual) {
            return false;
        }
    }

    ID3D11DeviceContext* ctx = input.context;

    // Resolve clipped viewport
    uint32_t vpX = 0u;
    uint32_t vpY = 0u;
    uint32_t vpW = input.rtWidth;
    uint32_t vpH = input.rtHeight;
    if (input.viewport.dwWidth > 0u && input.viewport.dwHeight > 0u) {
        const uint32_t l = std::min<uint32_t>(input.viewport.dwX, input.rtWidth);
        const uint32_t t = std::min<uint32_t>(input.viewport.dwY, input.rtHeight);
        const uint32_t r = std::min<uint32_t>(l + input.viewport.dwWidth, input.rtWidth);
        const uint32_t b = std::min<uint32_t>(t + input.viewport.dwHeight, input.rtHeight);
        if (l < r && t < b) {
            vpX = l;
            vpY = t;
            vpW = r - l;
            vpH = b - t;
        }
    }

    const bool wantBloom = input.enableBloom && (input.bloomStrength > 0.001f);
    const bool wantDistort = input.enableHeatHaze &&
                             (activeDistortionCount_ > 0u) &&
                             (input.targetColorTex != nullptr) &&
                             (input.fxaaScratchTex != nullptr) &&
                             (input.fxaaScratchSrv != nullptr);
    const bool needOffscreenRts = wantBloom || wantDistort;
    if (needOffscreenRts && !EnsureRenderTargets(input.rtWidth, input.rtHeight)) {
        return false;
    }

    // Reconstruct D3D11 linear-depth orientation sign (supports LH, RH, and ortho projections)
    const float p33 = input.proj.m[2][2];
    const float p43 = input.proj.m[3][2];
    const float p34 = input.proj.m[2][3];
    const float p44 = input.proj.m[3][3];
    auto linearZRaw = [&](float ndcZ) noexcept -> float {
        const float denom = ndcZ * p34 - p33;
        const float safe = (std::fabs(denom) < 1.0e-6f) ? ((denom < 0.0f) ? -1.0e-6f : 1.0e-6f) : denom;
        return (p43 - ndcZ * p44) / safe;
    };
    const float z0 = linearZRaw(0.0f);
    const float z1 = linearZRaw(0.99f);
    const float forwardZSign = (z1 >= z0) ? 1.0f : -1.0f;

    // Extract orthonormal camera basis from row-vector view matrix
    float camRightRaw[3] = {input.view.m[0][0], input.view.m[1][0], input.view.m[2][0]};
    float camUpRaw[3]    = {input.view.m[0][1], input.view.m[1][1], input.view.m[2][1]};
    float camFwdRaw[3]   = {
        input.view.m[0][2] * forwardZSign,
        input.view.m[1][2] * forwardZSign,
        input.view.m[2][2] * forwardZSign,
    };
    float camRight[3]{}, camUp[3]{}, camFwd[3]{}, sunDirNorm[3]{};
    Vec3Normalize(camRightRaw, camRight);
    Vec3Normalize(camUpRaw, camUp);
    Vec3Normalize(camFwdRaw, camFwd);
    Vec3Normalize(input.sunDir, sunDirNorm);

    // Prepare simultaneous D3D11_DSV_READ_ONLY_DEPTH + R32_FLOAT Depth SRV for Soft Particles
    // using the read-only DSV cached per input.depthTex (invalidated on pointer change or ReleaseRenderTargets).
    ID3D11DepthStencilView* activeDsv = input.targetDsv;
    ID3D11ShaderResourceView* activeDepthSrv = nullptr;
    bool softParticlesAvailable = false;

    auto unbindAll = [&]() noexcept {
        ID3D11ShaderResourceView* nullSrvs[4] = {nullptr, nullptr, nullptr, nullptr};
        ctx->PSSetShaderResources(0u, 4u, nullSrvs);
        ctx->OMSetRenderTargets(0u, nullptr, nullptr);
    };
    unbindAll();

    if (input.depthTex != nullptr && input.depthSrv != nullptr) {
        if (ID3D11DepthStencilView* cachedRoDsv = EnsureReadOnlyDepthDsv(input.depthTex)) {
            activeDsv = cachedRoDsv;
            activeDepthSrv = input.depthSrv;
            softParticlesAvailable = true;
        } else {
            // FL 10_0 / 10_1 fallback: copy depth texture so targetDsv + depthCopySrv bind without hazard
            D3D11_TEXTURE2D_DESC dDesc{};
            input.depthTex->GetDesc(&dDesc);
            if (EnsureDepthCopyTarget(dDesc.Width, dDesc.Height)) {
                ctx->CopyResource(depthCopyTex_, input.depthTex);
                activeDsv = input.targetDsv;
                activeDepthSrv = depthCopySrv_;
                softParticlesAvailable = true;
            }
        }
    }

    // Upload VfxFrameCB (b0)
    VfxFrameCb frameCb{};
    frameCb.viewProj = MultiplyD3DMatrix(input.view, input.proj);
    frameCb.camPosInvW[0] = input.cameraWorldPos[0];
    frameCb.camPosInvW[1] = input.cameraWorldPos[1];
    frameCb.camPosInvW[2] = input.cameraWorldPos[2];
    frameCb.camPosInvW[3] = 1.0f / static_cast<float>(input.rtWidth);
    frameCb.camRightInvH[0] = camRight[0];
    frameCb.camRightInvH[1] = camRight[1];
    frameCb.camRightInvH[2] = camRight[2];
    frameCb.camRightInvH[3] = 1.0f / static_cast<float>(input.rtHeight);
    frameCb.camUp[0] = camUp[0];
    frameCb.camUp[1] = camUp[1];
    frameCb.camUp[2] = camUp[2];
    frameCb.camFwd[0] = camFwd[0];
    frameCb.camFwd[1] = camFwd[1];
    frameCb.camFwd[2] = camFwd[2];
    frameCb.sunDir[0] = sunDirNorm[0];
    frameCb.sunDir[1] = sunDirNorm[1];
    frameCb.sunDir[2] = sunDirNorm[2];
    frameCb.sunDiffuse[0] = input.sunDiffuse[0];
    frameCb.sunDiffuse[1] = input.sunDiffuse[1];
    frameCb.sunDiffuse[2] = input.sunDiffuse[2];
    frameCb.sunAmbient[0] = input.sunAmbient[0];
    frameCb.sunAmbient[1] = input.sunAmbient[1];
    frameCb.sunAmbient[2] = input.sunAmbient[2];
    frameCb.depthProjParams[0] = p33;
    frameCb.depthProjParams[1] = p43;
    frameCb.depthProjParams[2] = p34;
    frameCb.depthProjParams[3] = p44;
    frameCb.depthSignAndFlags[0] = forwardZSign;
    frameCb.depthSignAndFlags[1] = softParticlesAvailable ? 1.0f : 0.0f;
    frameCb.depthSignAndFlags[2] = (input.dynamicLightsCb != nullptr) ? 1.0f : 0.0f;

    {
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx->Map(frameCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped)) || !mapped.pData) {
            return false;
        }
        std::memcpy(mapped.pData, &frameCb, sizeof(frameCb));
        ctx->Unmap(frameCb_, 0u);
    }

    D3D11_VIEWPORT fullVp{};
    fullVp.TopLeftX = static_cast<float>(vpX);
    fullVp.TopLeftY = static_cast<float>(vpY);
    fullVp.Width = static_cast<float>(vpW);
    fullVp.Height = static_cast<float>(vpH);
    fullVp.MinDepth = 0.0f;
    fullVp.MaxDepth = 1.0f;

    const float zeroColor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
    const float blendFactor[4] = {0.0f, 0.0f, 0.0f, 0.0f};

    // --- PASS 1: Transparent VFX (MRT mainColor + emissive, Read-Only Depth + Depth SRV) ---
    if (wantBloom) {
        ctx->ClearRenderTargetView(emissiveRt_.rtv, zeroColor);
        ID3D11RenderTargetView* mrtRtvs[2] = {input.targetRtv, emissiveRt_.rtv};
        ctx->OMSetRenderTargets(2u, mrtRtvs, activeDsv);
    } else {
        ID3D11RenderTargetView* rtvs[1] = {input.targetRtv};
        ctx->OMSetRenderTargets(1u, rtvs, activeDsv);
    }
    ctx->RSSetViewports(1u, &fullVp);
    ctx->RSSetState(rsNoCull_);
    ctx->OMSetDepthStencilState(activeDsv ? dssDepthReadOnly_ : dssDepthDisabled_, 0u);
    ctx->IASetInputLayout(vfxInputLayout_);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vfxVs_, nullptr, 0u);
    ctx->PSSetShader(vfxPs_, nullptr, 0u);
    ctx->VSSetConstantBuffers(0u, 1u, &frameCb_);
    ctx->PSSetConstantBuffers(0u, 1u, &frameCb_);
    ctx->PSSetConstantBuffers(1u, 1u, &drawCb_);
    if (input.dynamicLightsCb) {
        ctx->PSSetConstantBuffers(3u, 1u, &input.dynamicLightsCb);
    }
    if (activeDepthSrv) {
        ctx->PSSetShaderResources(2u, 1u, &activeDepthSrv);
    }

    auto submitChunkedDraw = [&](const std::vector<VfxVertex>& verts) {
        if (verts.empty()) return;
        constexpr uint32_t kMaxBatchVerts = 12000u; // multiple of 6 (2000 quads)
        const uint32_t totalVerts = static_cast<uint32_t>(verts.size());
        const UINT stride = static_cast<UINT>(sizeof(VfxVertex));
        const UINT offset = 0u;
        uint32_t cursor = 0u;
        while (cursor < totalVerts) {
            const uint32_t chunk = std::min<uint32_t>(kMaxBatchVerts, totalVerts - cursor);
            uint32_t startVert = 0u;
            if (!UploadVertices(ctx, verts.data() + cursor, chunk, startVert)) {
                break;
            }
            ctx->IASetVertexBuffers(0u, 1u, &vertexBuf_, &stride, &offset);
            ctx->Draw(chunk, startVert);
            cursor += chunk;
        }
    };

    auto submitVfxBatch = [&](
        const VfxLayerSpec& layer,
        const std::vector<VfxVertex>& verts
    ) {
        if (verts.empty()) return;

        const uint32_t blendModeIdx =
            (layer.blend == VfxBlendMode::PremulAlpha) ? 1u :
            (layer.blend == VfxBlendMode::Additive ? 2u : 0u);
        ID3D11BlendState* bs =
            (blendModeIdx == 1u) ? bsPremulAlpha_ :
            (blendModeIdx == 2u ? bsAdditive_ : bsAlpha_);
        ctx->OMSetBlendState(bs, blendFactor, 0xFFFFFFFFu);

        VfxDrawCb dcb{};
        dcb.gridAndBoost[0] = static_cast<float>(std::max<uint32_t>(1u, layer.gridCols));
        dcb.gridAndBoost[1] = static_cast<float>(std::max<uint32_t>(1u, layer.gridRows));
        dcb.gridAndBoost[2] = layer.emissiveBoost;
        dcb.gridAndBoost[3] = layer.distortionStrength;
        dcb.lightingWeights[0] = layer.sunLightWeight;
        dcb.lightingWeights[1] = layer.ambientWeight;
        dcb.lightingWeights[2] = layer.dynamicLightWeight;
        dcb.lightingWeights[3] = layer.transmissionWeight;
        dcb.softAndMisc[0] = layer.softFadeDist;
        dcb.softAndMisc[1] = (layer.type == VfxLayerType::GroundRing) ? 1.0f : 0.0f;
        dcb.drawFlags[0] = layer.frameCrossfade ? 1u : 0u;
        dcb.drawFlags[1] = blendModeIdx;
        dcb.drawFlags[2] = !layer.lightmapTex.empty() ? 1u : 0u;
        dcb.drawFlags[3] = layer.litSmoke ? 1u : 0u;

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(ctx->Map(drawCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped)) || !mapped.pData) {
            return;
        }
        std::memcpy(mapped.pData, &dcb, sizeof(dcb));
        ctx->Unmap(drawCb_, 0u);

        ID3D11ShaderResourceView* srvs[2] = {
            ResolveVfxTexture(input, layer.albedoTex, false),
            ResolveVfxTexture(input, layer.lightmapTex, true),
        };
        ctx->PSSetShaderResources(0u, 2u, srvs);
        ID3D11SamplerState* samps[2] = {
            (layer.type == VfxLayerType::Ribbon) ? sampLinearWrapU_ : sampLinearClamp_,
            sampPointClamp_,
        };
        ctx->PSSetSamplers(0u, 2u, samps);

        submitChunkedDraw(verts);
    };

    // Build global sorted draw order across all active preset layers by sortOrder ascending
    struct LayerBatchKey {
        int32_t sortOrder;
        uint32_t presetIndex;
        uint32_t layerIdx;
    };
    std::vector<LayerBatchKey> activeLayers;
    activeLayers.reserve(32u);
    auto registerLayerKey = [&](uint32_t presetIndex, uint32_t layerIdx) {
        if (presetIndex >= presets_.size() || layerIdx >= presets_[presetIndex].layers.size()) return;
        const VfxLayerSpec& l = presets_[presetIndex].layers[layerIdx];
        if (!l.enabled || l.type == VfxLayerType::DynamicLight ||
            l.type == VfxLayerType::DistortionRing || l.blend == VfxBlendMode::Distortion) {
            return;
        }
        for (const auto& k : activeLayers) {
            if (k.presetIndex == presetIndex && k.layerIdx == layerIdx) return;
        }
        activeLayers.push_back(LayerBatchKey{l.sortOrder, presetIndex, layerIdx});
    };

    for (const VfxParticle& p : particles_) {
        if (p.active) registerLayerKey(p.presetIndex, p.layerIdx);
    }
    for (const VfxRibbon& r : ribbons_) {
        if (r.active && r.pointCount >= 2u) registerLayerKey(r.presetIndex, r.layerIdx);
    }
    for (const VfxInstance& inst : instances_) {
        if (inst.active && inst.isSustained && inst.hasEndPos && inst.presetIndex < presets_.size()) {
            const VfxPresetSpec& preset = presets_[inst.presetIndex];
            if (preset.primarySegmentLayerIdx < preset.layers.size()) {
                registerLayerKey(inst.presetIndex, preset.primarySegmentLayerIdx);
            }
        }
    }

    std::stable_sort(activeLayers.begin(), activeLayers.end(), [](const LayerBatchKey& a, const LayerBatchKey& b) {
        if (a.sortOrder != b.sortOrder) return a.sortOrder < b.sortOrder;
        if (a.presetIndex != b.presetIndex) return a.presetIndex < b.presetIndex;
        return a.layerIdx < b.layerIdx;
    });

    static constexpr float kWhite3[3] = {1.0f, 1.0f, 1.0f};
    uint64_t frameParticlesDrawn = 0u;
    uint64_t frameRibbonsDrawn = 0u;
    bool hadEmissiveDraw = false;

    for (const LayerBatchKey& lk : activeLayers) {
        const VfxLayerSpec& layer = presets_[lk.presetIndex].layers[lk.layerIdx];
        vertScratch_.clear();

        if (layer.type == VfxLayerType::Ribbon) {
            for (const VfxRibbon& rib : ribbons_) {
                if (!rib.active || rib.presetIndex != lk.presetIndex ||
                    rib.layerIdx != lk.layerIdx || rib.pointCount < 2u) {
                    continue;
                }
                ++frameRibbonsDrawn;
                for (uint32_t k = 0u; k + 1u < rib.pointCount; ++k) {
                    const VfxRibbonPoint& a = rib.points[k];
                    const VfxRibbonPoint& b = rib.points[k + 1u];
                    const float ua = std::clamp(a.age / std::max(a.life, 1.0e-4f), 0.0f, 1.0f);
                    const float ub = std::clamp(b.age / std::max(b.life, 1.0e-4f), 0.0f, 1.0f);
                    const float sa = a.baseSize * layer.sizeOverLife.Eval(ua, 1.0f) * 0.5f;
                    const float sb = b.baseSize * layer.sizeOverLife.Eval(ub, 1.0f) * 0.5f;

                    const float tangRaw[3] = {b.x - a.x, b.y - a.y, b.z - a.z};
                    const float viewARaw[3] = {
                        input.cameraWorldPos[0] - a.x,
                        input.cameraWorldPos[1] - a.y,
                        input.cameraWorldPos[2] - a.z,
                    };
                    float tang[3]{}, viewA[3]{}, sideRaw[3]{}, side[3]{};
                    Vec3Normalize(tangRaw, tang);
                    Vec3Normalize(viewARaw, viewA);
                    Vec3Cross(tang, viewA, sideRaw);
                    Vec3Normalize(sideRaw, side);

                    const float p0[3] = {a.x - side[0] * sa, a.y - side[1] * sa, a.z - side[2] * sa};
                    const float p1[3] = {b.x - side[0] * sb, b.y - side[1] * sb, b.z - side[2] * sb};
                    const float p2[3] = {b.x + side[0] * sb, b.y + side[1] * sb, b.z + side[2] * sb};
                    const float p3[3] = {a.x + side[0] * sa, a.y + side[1] * sa, a.z + side[2] * sa};

                    float colA[3]{}, colB[3]{};
                    layer.colorOverLife.Eval(ua, kWhite3, colA);
                    layer.colorOverLife.Eval(ub, kWhite3, colB);
                    const float alA = layer.alphaOverLife.Eval(ua, 1.0f);
                    const float alB = layer.alphaOverLife.Eval(ub, 1.0f);
                    const float emDef = (layer.emissiveBoost > 0.0f) ? 1.0f : 0.0f;
                    const float emA = layer.emissiveOverLife.Eval(ua, emDef);
                    const float emB = layer.emissiveOverLife.Eval(ub, emDef);
                    const float bbA = layer.blackbodyTempOverLife.Eval(ua, 0.0f);
                    const float bbB = layer.blackbodyTempOverLife.Eval(ub, 0.0f);
                    const float u0 = static_cast<float>(k) * 0.35f;
                    const float u1 = static_cast<float>(k + 1u) * 0.35f;

                    const float* vPts[6] = {p0, p1, p2, p0, p2, p3};
                    const float vUvs[6][2] = {{u0, 0.0f}, {u1, 0.0f}, {u1, 1.0f}, {u0, 0.0f}, {u1, 1.0f}, {u0, 1.0f}};
                    const float* vCols[6] = {colA, colB, colB, colA, colB, colA};
                    const float vAls[6] = {alA, alB, alB, alA, alB, alA};
                    const float vBbs[6] = {bbA, bbB, bbB, bbA, bbB, bbA};
                    const float vEms[6] = {emA, emB, emB, emA, emB, emA};
                    for (int m = 0; m < 6; ++m) {
                        VfxVertex v{};
                        v.pos[0] = vPts[m][0];
                        v.pos[1] = vPts[m][1];
                        v.pos[2] = vPts[m][2];
                        v.uv[0] = vUvs[m][0];
                        v.uv[1] = vUvs[m][1];
                        v.color[0] = vCols[m][0] * rib.tint[0];
                        v.color[1] = vCols[m][1] * rib.tint[1];
                        v.color[2] = vCols[m][2] * rib.tint[2];
                        v.color[3] = vAls[m];
                        v.params[0] = 0.0f;
                        v.params[1] = vBbs[m];
                        v.params[2] = vEms[m];
                        v.params[3] = 0.0f;
                        vertScratch_.push_back(v);
                    }
                }
            }
        } else {
            // Collect matching particles
            sortIdxScratch_.clear();
            sortDistScratch_.clear();
            for (uint32_t pi = 0u; pi < kVfxMaxParticles; ++pi) {
                const VfxParticle& p = particles_[pi];
                if (!p.active || p.presetIndex != lk.presetIndex || p.layerIdx != lk.layerIdx) {
                    continue;
                }
                sortIdxScratch_.push_back(pi);
                if (layer.blend != VfxBlendMode::Additive) {
                    const float dx = p.x - input.cameraWorldPos[0];
                    const float dy = p.y - input.cameraWorldPos[1];
                    const float dz = p.z - input.cameraWorldPos[2];
                    sortDistScratch_.push_back(dx * dx + dy * dy + dz * dz);
                }
            }

            if (layer.blend != VfxBlendMode::Additive && sortIdxScratch_.size() > 1u) {
                // Sort indices back-to-front by camera distance squared
                std::vector<uint32_t> order(sortIdxScratch_.size());
                for (uint32_t i = 0u; i < static_cast<uint32_t>(order.size()); ++i) order[i] = i;
                std::sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
                    return sortDistScratch_[a] > sortDistScratch_[b];
                });
                std::vector<uint32_t> sorted(sortIdxScratch_.size());
                for (size_t i = 0u; i < order.size(); ++i) sorted[i] = sortIdxScratch_[order[i]];
                sortIdxScratch_.swap(sorted);
            }

            const float totalFrames = static_cast<float>(std::max<uint32_t>(1u, layer.gridCols * layer.gridRows));
            const float emDef = (layer.emissiveBoost > 0.0f) ? 1.0f : 0.0f;

            for (uint32_t pi : sortIdxScratch_) {
                const VfxParticle& p = particles_[pi];
                const float u = std::clamp(p.age / std::max(p.life, 1.0e-4f), 0.0f, 1.0f);
                const float sz = p.baseSize * layer.sizeOverLife.Eval(u, 1.0f);
                const float al = layer.alphaOverLife.Eval(u, 1.0f);
                float col3[3]{};
                layer.colorOverLife.Eval(u, kWhite3, col3);
                const float col4[4] = {col3[0] * p.tint[0], col3[1] * p.tint[1], col3[2] * p.tint[2], al};
                const float bb = layer.blackbodyTempOverLife.Eval(u, 0.0f);
                const float em = layer.emissiveOverLife.Eval(u, emDef);
                const float frameF = (layer.frameRate > 0.0f)
                    ? (p.frameStart + p.age * layer.frameRate)
                    : (p.frameStart + u * std::max(0.0f, totalFrames - 1.0f - p.frameStart));

                float rx = 0.0f, ry = 0.0f, rz = 0.0f;
                float ux = 0.0f, uy = 0.0f, uz = 0.0f;
                float hw = sz * 0.5f;
                float hh = sz * 0.5f;

                if (layer.type == VfxLayerType::GroundRing) {
                    const float ca = std::cos(p.rot);
                    const float sa = std::sin(p.rot);
                    rx = ca;  ry = sa; rz = 0.0f;
                    ux = -sa; uy = ca; uz = 0.0f;
                } else if (layer.type == VfxLayerType::SparkStreak || layer.velocityStretch > 0.0f) {
                    const float spd = std::sqrt(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz);
                    float dir[3] = {camUp[0], camUp[1], camUp[2]};
                    if (spd > 0.05f) {
                        dir[0] = p.vx / spd;
                        dir[1] = p.vy / spd;
                        dir[2] = p.vz / spd;
                    }
                    const float toCamRaw[3] = {
                        input.cameraWorldPos[0] - p.x,
                        input.cameraWorldPos[1] - p.y,
                        input.cameraWorldPos[2] - p.z,
                    };
                    float toCam[3]{}, sideRaw[3]{}, side[3]{};
                    Vec3Normalize(toCamRaw, toCam);
                    Vec3Cross(dir, toCam, sideRaw);
                    Vec3Normalize(sideRaw, side);
                    rx = dir[0];  ry = dir[1];  rz = dir[2];
                    ux = side[0]; uy = side[1]; uz = side[2];
                    hw = (sz + spd * layer.velocityStretch) * 0.5f;
                    hh = sz * 0.5f;
                } else {
                    const float ca = std::cos(p.rot);
                    const float sa = std::sin(p.rot);
                    rx = camRight[0] * ca + camUp[0] * sa;
                    ry = camRight[1] * ca + camUp[1] * sa;
                    rz = camRight[2] * ca + camUp[2] * sa;
                    ux = -camRight[0] * sa + camUp[0] * ca;
                    uy = -camRight[1] * sa + camUp[1] * ca;
                    uz = -camRight[2] * sa + camUp[2] * ca;
                }

                const float p0[3] = {p.x - rx * hw - ux * hh, p.y - ry * hw - uy * hh, p.z - rz * hw - uz * hh};
                const float p1[3] = {p.x + rx * hw - ux * hh, p.y + ry * hw - uy * hh, p.z + rz * hw - uz * hh};
                const float p2[3] = {p.x + rx * hw + ux * hh, p.y + ry * hw + uy * hh, p.z + rz * hw + uz * hh};
                const float p3[3] = {p.x - rx * hw + ux * hh, p.y - ry * hw + uy * hh, p.z - rz * hw + uz * hh};
                PushQuadVerts(vertScratch_, p0, p1, p2, p3, col4, frameF, bb, em, p.rot);
                ++frameParticlesDrawn;
            }

            // Direct live TracerAmmo segments (origin -> endPos) strictly on the preset's primary bolt layer
            if (layer.type == VfxLayerType::SparkStreak &&
                lk.layerIdx == presets_[lk.presetIndex].primarySegmentLayerIdx) {
                for (const VfxInstance& inst : instances_) {
                    if (!inst.active || !inst.isSustained || !inst.hasEndPos ||
                        inst.presetIndex != lk.presetIndex) {
                        continue;
                    }
                    const float seg[3] = {
                        inst.endPos[0] - inst.origin[0],
                        inst.endPos[1] - inst.origin[1],
                        inst.endPos[2] - inst.origin[2],
                    };
                    const float segLen = std::sqrt(seg[0] * seg[0] + seg[1] * seg[1] + seg[2] * seg[2]);
                    if (segLen <= 1.0e-4f) {
                        continue;
                    }
                    const float mid[3] = {
                        (inst.origin[0] + inst.endPos[0]) * 0.5f,
                        (inst.origin[1] + inst.endPos[1]) * 0.5f,
                        (inst.origin[2] + inst.endPos[2]) * 0.5f,
                    };
                    const float dir[3] = {seg[0] / segLen, seg[1] / segLen, seg[2] / segLen};
                    const float toCamRaw[3] = {
                        input.cameraWorldPos[0] - mid[0],
                        input.cameraWorldPos[1] - mid[1],
                        input.cameraWorldPos[2] - mid[2],
                    };
                    float toCam[3]{}, sideRaw[3]{}, side[3]{};
                    Vec3Normalize(toCamRaw, toCam);
                    Vec3Cross(dir, toCam, sideRaw);
                    Vec3Normalize(sideRaw, side);

                    const float hh = std::max(0.04f, layer.size.minVal * inst.scale * 0.5f);
                    float col3[3]{};
                    layer.colorOverLife.Eval(0.25f, kWhite3, col3);
                    const float col4[4] = {
                        col3[0] * inst.tint[0],
                        col3[1] * inst.tint[1],
                        col3[2] * inst.tint[2],
                        1.0f,
                    };
                    const float p0[3] = {inst.origin[0] - side[0] * hh, inst.origin[1] - side[1] * hh, inst.origin[2] - side[2] * hh};
                    const float p1[3] = {inst.endPos[0] - side[0] * hh, inst.endPos[1] - side[1] * hh, inst.endPos[2] - side[2] * hh};
                    const float p2[3] = {inst.endPos[0] + side[0] * hh, inst.endPos[1] + side[1] * hh, inst.endPos[2] + side[2] * hh};
                    const float p3[3] = {inst.origin[0] + side[0] * hh, inst.origin[1] + side[1] * hh, inst.origin[2] + side[2] * hh};
                    PushQuadVerts(vertScratch_, p0, p1, p2, p3, col4, 0.0f, 0.0f, 1.0f, 0.0f);
                    ++frameParticlesDrawn;
                }
            }
        }

        if (!vertScratch_.empty()) {
            submitVfxBatch(layer, vertScratch_);
            if (layer.emissiveBoost > 0.001f || layer.blend == VfxBlendMode::Additive) {
                hadEmissiveDraw = true;
            }
        }
    }

    // --- PASS 1B: 3D Toroidal Weather Volume (Rain Streaks + Ground Splash Rings / 3D Swirling Snow) ---
    // Exact parity with tools/vfx_viewer/index.html Section 9B; emissiveBoost = 0.0f so snow never blooms.
    uint64_t frameWeatherDrawn = 0u;
    if (wantWeather) {
        const VfxWeatherVolumeSpec* weatherSpec = nullptr;
        VfxWeatherVolumeSpec fallbackWeatherSpec{};
        if (activeWeather_.weatherType == dx7_bridge::kWeatherTypeRain) {
            const VfxPresetSpec* preset = FindPreset("weather_rain");
            if (preset && preset->hasWeatherVolume && preset->weatherVolume.mode == VfxWeatherMode::Rain) {
                weatherSpec = &preset->weatherVolume;
            } else {
                fallbackWeatherSpec = VfxWeatherVolumeSpec::MakeDefaultRain();
                weatherSpec = &fallbackWeatherSpec;
            }
        } else if (activeWeather_.weatherType == dx7_bridge::kWeatherTypeSnow) {
            const VfxPresetSpec* preset = FindPreset("weather_snow");
            if (preset && preset->hasWeatherVolume && preset->weatherVolume.mode == VfxWeatherMode::Snow) {
                weatherSpec = &preset->weatherVolume;
            } else {
                fallbackWeatherSpec = VfxWeatherVolumeSpec::MakeDefaultSnow();
                weatherSpec = &fallbackWeatherSpec;
            }
        }

        if (weatherSpec != nullptr) {
            const VfxWeatherVolumeSpec& spec = *weatherSpec;
            const float inten = std::clamp(activeWeather_.intensity, 0.0f, 1.5f);
            const float simT = simElapsedSec_;
            const float col[3] = {spec.color[0], spec.color[1], spec.color[2]};
            const float camFadeNear = spec.camFadeNear;
            const float camFadeSpan = std::max(0.01f, spec.camFadeSpan);

            auto getWeatherFocus = [&](float lerpFactor, float outFocus[3]) noexcept {
                const float groundRefZ = SampleWeatherTerrainZ(
                    activeWeather_, input.cameraWorldPos[0], input.cameraWorldPos[1]
                );
                float fx = input.cameraWorldPos[0] + camFwd[0] * 22.0f;
                float fy = input.cameraWorldPos[1] + camFwd[1] * 22.0f;
                if (camFwd[2] < -0.08f) {
                    const float tHit = std::clamp(
                        (groundRefZ - input.cameraWorldPos[2]) / camFwd[2], 2.0f, 34.0f
                    );
                    fx = input.cameraWorldPos[0] + camFwd[0] * tHit;
                    fy = input.cameraWorldPos[1] + camFwd[1] * tHit;
                }
                outFocus[0] = input.cameraWorldPos[0] + (fx - input.cameraWorldPos[0]) * lerpFactor;
                outFocus[1] = input.cameraWorldPos[1] + (fy - input.cameraWorldPos[1]) * lerpFactor;
                outFocus[2] = groundRefZ;
            };

            float focus[3]{};
            float nearFocus[3]{};
            getWeatherFocus(0.76f, focus);
            getWeatherFocus(0.52f, nearFocus);

            float windX = weatherWindStrength_ * spec.windScale;
            float windY = windX * 0.32f;
            if ((activeWeather_.flags & dx7_bridge::kWeatherFlagHasWindVel) != 0u) {
                const float horizSq =
                    activeWeather_.windVel[0] * activeWeather_.windVel[0] +
                    activeWeather_.windVel[1] * activeWeather_.windVel[1];
                if (std::isfinite(horizSq) && horizSq > 0.0025f) {
                    windX = std::clamp(activeWeather_.windVel[0], -20.0f, 20.0f);
                    windY = std::clamp(activeWeather_.windVel[1], -20.0f, 20.0f);
                }
            }

            auto submitWeatherBatch = [&](
                const std::string& texStem,
                uint32_t gridCols,
                uint32_t gridRows,
                float softDist,
                const std::vector<VfxVertex>& verts
            ) {
                if (verts.empty()) return;
                ctx->OMSetBlendState(bsAlpha_, blendFactor, 0xFFFFFFFFu);

                VfxDrawCb dcb{};
                dcb.gridAndBoost[0] = static_cast<float>(std::max<uint32_t>(1u, gridCols));
                dcb.gridAndBoost[1] = static_cast<float>(std::max<uint32_t>(1u, gridRows));
                dcb.gridAndBoost[2] = 0.0f; // emissiveBoost = 0.0f (snow/rain never bloom)
                dcb.gridAndBoost[3] = 0.0f;
                dcb.lightingWeights[0] = spec.sunWeight;
                dcb.lightingWeights[1] = spec.ambientWeight;
                dcb.lightingWeights[2] = spec.dynLightWeight;
                dcb.lightingWeights[3] = 0.52f;
                dcb.softAndMisc[0] = softDist;
                dcb.drawFlags[0] = 0u; // frameCrossfade = false
                dcb.drawFlags[1] = 0u; // blendMode = Alpha
                dcb.drawFlags[2] = 0u; // hasLightmap = false
                dcb.drawFlags[3] = 1u; // litSmoke = true (sun + ambient + 32 DynamicLightsCB)

                D3D11_MAPPED_SUBRESOURCE mapped{};
                if (FAILED(ctx->Map(drawCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped)) || !mapped.pData) {
                    return;
                }
                std::memcpy(mapped.pData, &dcb, sizeof(dcb));
                ctx->Unmap(drawCb_, 0u);

                ID3D11ShaderResourceView* srvs[2] = {
                    ResolveVfxTexture(input, texStem, false),
                    fallbackLightmapSrv_,
                };
                ctx->PSSetShaderResources(0u, 2u, srvs);
                ID3D11SamplerState* samps[2] = {sampLinearClamp_, sampPointClamp_};
                ctx->PSSetSamplers(0u, 2u, samps);

                submitChunkedDraw(verts);
            };

            constexpr uint32_t kWeatherBaseSeed = 1337u;

            if (spec.mode == VfxWeatherMode::Rain) {
                // 1. World-locked terrain-conforming ground splash rings (drawn before streaks)
                if (spec.splashEnabled) {
                    const float cellSz = std::max(1.0f, spec.splashCellSize);
                    const float ext = spec.splashGridExtent;
                    const float cycleSec = std::max(0.15f, spec.splashCycleSec);
                    const float sMin = spec.splashSize.minVal;
                    const float sMax = spec.splashSize.maxVal;
                    const float sAlpha = spec.splashAlpha * std::min(1.15f, inten);
                    const float prob = std::min(1.0f, spec.splashProbability * inten);

                    const int32_t minCx = static_cast<int32_t>(std::floor((focus[0] - ext) / cellSz));
                    const int32_t maxCx = static_cast<int32_t>(std::ceil((focus[0] + ext) / cellSz));
                    const int32_t minCy = static_cast<int32_t>(std::floor((focus[1] - ext) / cellSz));
                    const int32_t maxCy = static_cast<int32_t>(std::ceil((focus[1] + ext) / cellSz));

                    vertScratch_.clear();
                    for (int32_t cy = minCy; cy <= maxCy; ++cy) {
                        for (int32_t cx = minCx; cx <= maxCx; ++cx) {
                            if (CellHash01(cx, cy, 17) > prob) continue;
                            const float period = cycleSec * (0.80f + 0.40f * CellHash01(cx, cy, 31));
                            const float phaseOff = CellHash01(cx, cy, 53) * period;
                            const int32_t cycleIdx = static_cast<int32_t>(std::floor((simT + phaseOff) / period));
                            const float u = PosMod(simT + phaseOff, period) / period;

                            const float jx = (CellHash01(cx + cycleIdx * 13, cy - cycleIdx * 7, 71) - 0.5f) * cellSz * 0.85f;
                            const float jy = (CellHash01(cx - cycleIdx * 11, cy + cycleIdx * 19, 97) - 0.5f) * cellSz * 0.85f;
                            const float wx = (static_cast<float>(cx) + 0.5f) * cellSz + jx;
                            const float wy = (static_cast<float>(cy) + 0.5f) * cellSz + jy;
                            const float dx = wx - focus[0];
                            const float dy = wy - focus[1];
                            const float distFocus = std::sqrt(dx * dx + dy * dy);
                            if (distFocus > ext) continue;

                            const float distFade = 1.0f - Smooth01(ext * 0.58f, ext, distFocus);
                            const float lifeFade = std::sin(u * kVfxPi) * std::pow(std::max(0.0f, 1.0f - u), 0.45f);
                            const float a = sAlpha * distFade * lifeFade;
                            if (a < 0.015f) continue;

                            const float halfSz = 0.5f * (sMin + (sMax - sMin) * std::pow(u, 0.72f));
                            const float rot = CellHash01(cx, cy, cycleIdx + 131) * kVfxTwoPi;
                            const float ca = std::cos(rot);
                            const float sa = std::sin(rot);
                            const float wz = SampleWeatherTerrainZ(activeWeather_, wx, wy) + 0.045f;
                            const float p0[3] = {wx - ca * halfSz + sa * halfSz, wy - sa * halfSz - ca * halfSz, wz};
                            const float p1[3] = {wx + ca * halfSz + sa * halfSz, wy + sa * halfSz - ca * halfSz, wz};
                            const float p2[3] = {wx + ca * halfSz - sa * halfSz, wy + sa * halfSz + ca * halfSz, wz};
                            const float p3[3] = {wx - ca * halfSz - sa * halfSz, wy - sa * halfSz + ca * halfSz, wz};
                            const float col4[4] = {col[0], col[1], col[2], a};
                            PushQuadVerts(vertScratch_, p0, p1, p2, p3, col4, 0.0f, 0.0f, 0.0f, rot);
                            ++frameWeatherDrawn;
                        }
                    }
                    const std::string& splashTex = spec.splashTex.empty()
                        ? std::string("vfx_weather_splash_ring")
                        : spec.splashTex;
                    submitWeatherBatch(splashTex, 1u, 1u, 0.0f, vertScratch_);
                }

                // 2. Layered 3D angled rain streaks (Near + Far toroidal volumes)
                const float fallMin = spec.fallSpeed.minVal;
                const float fallMax = spec.fallSpeed.maxVal;
                const float lenMin = spec.streakLength.minVal;
                const float lenMax = spec.streakLength.maxVal;
                const float widMin = spec.streakWidth.minVal;
                const float widMax = spec.streakWidth.maxVal;

                struct RainBand {
                    uint32_t count;
                    const float* box;
                    float alpha;
                    float lenMul;
                    float widMul;
                    const float* center;
                    uint32_t salt;
                };
                const RainBand bands[2] = {
                    {static_cast<uint32_t>(std::lround(static_cast<float>(spec.nearCount) * inten)), spec.nearBox, spec.nearAlpha, 1.0f, 1.0f, nearFocus, 1009u},
                    {static_cast<uint32_t>(std::lround(static_cast<float>(spec.farCount) * inten)),  spec.farBox,  spec.farAlpha,  1.25f, 1.22f, focus, 2027u},
                };

                vertScratch_.clear();
                for (const RainBand& band : bands) {
                    const float bx = band.box[0];
                    const float by = band.box[1];
                    const float bz = band.box[2];
                    const float cxB = band.center[0];
                    const float cyB = band.center[1];
                    const float ox = cxB - bx * 0.5f;
                    const float oy = cyB - by * 0.5f;
                    VfxSplitMix32 rng(kWeatherBaseSeed ^ band.salt);

                    for (uint32_t i = 0u; i < band.count; ++i) {
                        const float r0 = rng.NextFloat01();
                        const float r1 = rng.NextFloat01();
                        const float r2 = rng.NextFloat01();
                        const float r3 = rng.NextFloat01();
                        const float r4 = rng.NextFloat01();

                        const float vx = windX * (0.85f + 0.30f * r4);
                        const float vy = windY * (0.85f + 0.30f * r4);
                        const float dropFallSpd = (fallMax > fallMin)
                            ? (fallMin + (fallMax - fallMin) * r3)
                            : (fallMin * (0.88f + 0.26f * r3));
                        const float vz = -dropFallSpd;

                        const float wx = ox + PosMod(r0 * bx + vx * simT - ox, bx);
                        const float wy = oy + PosMod(r1 * by + vy * simT - oy, by);
                        const float groundZ = SampleWeatherTerrainZ(activeWeather_, wx, wy);
                        const float oz = groundZ - 0.2f;
                        const float wz = oz + PosMod(r2 * bz + vz * simT - oz, bz);
                        const float relZ = wz - groundZ;
                        if (relZ < 0.08f) continue;

                        const float toCam[3] = {
                            input.cameraWorldPos[0] - wx,
                            input.cameraWorldPos[1] - wy,
                            input.cameraWorldPos[2] - wz,
                        };
                        const float distCam = std::sqrt(
                            toCam[0] * toCam[0] + toCam[1] * toCam[1] + toCam[2] * toCam[2]
                        );
                        if (distCam <= 1.0e-4f) continue;
                        const float camFade = Smooth01(camFadeNear, camFadeNear + camFadeSpan, distCam);
                        if (camFade <= 0.01f) continue;

                        const float fxEdge = 1.0f - Smooth01(bx * 0.36f, bx * 0.50f, std::fabs(wx - cxB));
                        const float fyEdge = 1.0f - Smooth01(by * 0.36f, by * 0.50f, std::fabs(wy - cyB));
                        const float zEdge = Smooth01(0.08f, 0.95f, relZ) * (1.0f - Smooth01(bz - 2.6f, bz, relZ));
                        const float a = band.alpha * camFade * fxEdge * fyEdge * zEdge * (0.72f + 0.40f * r4);
                        if (a < 0.012f) continue;

                        const float invSpd = 1.0f / std::max(1.0e-4f, std::sqrt(vx * vx + vy * vy + vz * vz));
                        const float dir[3] = {vx * invSpd, vy * invSpd, vz * invSpd};
                        const float toCamNorm[3] = {toCam[0] / distCam, toCam[1] / distCam, toCam[2] / distCam};
                        float sideRaw[3]{};
                        Vec3Cross(dir, toCamNorm, sideRaw);
                        float side[3]{};
                        const float sideLenSq =
                            sideRaw[0] * sideRaw[0] + sideRaw[1] * sideRaw[1] + sideRaw[2] * sideRaw[2];
                        if (sideLenSq > 1.0e-8f) {
                            const float invS = 1.0f / std::sqrt(sideLenSq);
                            side[0] = sideRaw[0] * invS;
                            side[1] = sideRaw[1] * invS;
                            side[2] = sideRaw[2] * invS;
                        } else {
                            side[0] = camRight[0];
                            side[1] = camRight[1];
                            side[2] = camRight[2];
                        }

                        const float hl = 0.5f * (lenMin + (lenMax - lenMin) * r3) * band.lenMul;
                        const float hw = 0.5f * (widMin + (widMax - widMin) * r4) * band.widMul;

                        const float p0[3] = {wx - dir[0] * hl - side[0] * hw, wy - dir[1] * hl - side[1] * hw, wz - dir[2] * hl - side[2] * hw};
                        const float p1[3] = {wx + dir[0] * hl - side[0] * hw, wy + dir[1] * hl - side[1] * hw, wz + dir[2] * hl - side[2] * hw};
                        const float p2[3] = {wx + dir[0] * hl + side[0] * hw, wy + dir[1] * hl + side[1] * hw, wz + dir[2] * hl + side[2] * hw};
                        const float p3[3] = {wx - dir[0] * hl + side[0] * hw, wy - dir[1] * hl + side[1] * hw, wz - dir[2] * hl + side[2] * hw};
                        const float col4[4] = {col[0], col[1], col[2], a};
                        PushQuadVerts(vertScratch_, p0, p1, p2, p3, col4, 0.0f, 0.0f, 0.0f, 0.0f);
                        ++frameWeatherDrawn;
                    }
                }
                const std::string& streakTex = spec.streakTex.empty()
                    ? std::string("vfx_weather_rain_streak")
                    : spec.streakTex;
                submitWeatherBatch(streakTex, 1u, 1u, spec.softFadeDist, vertScratch_);
            } else if (spec.mode == VfxWeatherMode::Snow) {
                const float fMin = spec.fallSpeed.minVal;
                const float fMax = spec.fallSpeed.maxVal;
                const float ampMin = spec.flutterAmp.minVal;
                const float ampMax = spec.flutterAmp.maxVal;
                const float frqMin = spec.flutterFreq.minVal;
                const float frqMax = spec.flutterFreq.maxVal;
                const uint32_t gridCols = std::max<uint32_t>(1u, spec.flakeGridCols);
                const uint32_t gridRows = std::max<uint32_t>(1u, spec.flakeGridRows);
                const uint32_t totalCells = std::max<uint32_t>(1u, gridCols * gridRows);

                struct SnowBand {
                    uint32_t count;
                    const float* box;
                    float alpha;
                    VfxRange sz;
                    const float* center;
                    uint32_t salt;
                };
                const SnowBand bands[2] = {
                    {static_cast<uint32_t>(std::lround(static_cast<float>(spec.nearCount) * inten)), spec.nearBox, spec.nearAlpha, spec.flakeSize,    nearFocus, 3049u},
                    {static_cast<uint32_t>(std::lround(static_cast<float>(spec.farCount) * inten)),  spec.farBox,  spec.farAlpha,  spec.farFlakeSize, focus,     4099u},
                };

                vertScratch_.clear();
                for (const SnowBand& band : bands) {
                    const float bx = band.box[0];
                    const float by = band.box[1];
                    const float bz = band.box[2];
                    const float cxB = band.center[0];
                    const float cyB = band.center[1];
                    const float ox = cxB - bx * 0.5f;
                    const float oy = cyB - by * 0.5f;
                    VfxSplitMix32 rng(kWeatherBaseSeed ^ band.salt);

                    for (uint32_t i = 0u; i < band.count; ++i) {
                        const float r0 = rng.NextFloat01();
                        const float r1 = rng.NextFloat01();
                        const float r2 = rng.NextFloat01();
                        const float r3 = rng.NextFloat01();
                        const float r4 = rng.NextFloat01();
                        const float r5 = rng.NextFloat01();

                        const float vz = -(fMin + (fMax - fMin) * r3);
                        const float vx = windX * (0.75f + 0.45f * r4);
                        const float vy = windY * (0.75f + 0.45f * r4);
                        const float amp = ampMin + (ampMax - ampMin) * r4;
                        const float freq = frqMin + (frqMax - frqMin) * r5;
                        const float ph = r5 * 62.8318f;

                        const float wx = ox + PosMod(r0 * bx + vx * simT - ox, bx) + std::sin(simT * freq + ph) * amp;
                        const float wy = oy + PosMod(r1 * by + vy * simT - oy, by) + std::cos(simT * freq * 0.87f + ph * 1.31f) * amp;
                        const float groundZ = SampleWeatherTerrainZ(activeWeather_, wx, wy);
                        const float wz = groundZ + PosMod(r2 * bz + vz * simT - groundZ, bz);
                        const float relZ = wz - groundZ;
                        if (relZ < 0.06f) continue;

                        const float dcx = input.cameraWorldPos[0] - wx;
                        const float dcy = input.cameraWorldPos[1] - wy;
                        const float dcz = input.cameraWorldPos[2] - wz;
                        const float distCam = std::sqrt(dcx * dcx + dcy * dcy + dcz * dcz);
                        const float camFade = Smooth01(camFadeNear, camFadeNear + camFadeSpan, distCam);
                        if (camFade <= 0.01f) continue;

                        const float fxEdge = 1.0f - Smooth01(bx * 0.36f, bx * 0.50f, std::fabs(wx - cxB));
                        const float fyEdge = 1.0f - Smooth01(by * 0.36f, by * 0.50f, std::fabs(wy - cyB));
                        const float zEdge = Smooth01(0.06f, 0.55f, relZ) * (1.0f - Smooth01(bz - 2.4f, bz, relZ));
                        const float a = band.alpha * camFade * fxEdge * fyEdge * zEdge * (0.72f + 0.36f * r3);
                        if (a < 0.015f) continue;

                        const float halfSz = 0.5f * (band.sz.minVal + (band.sz.maxVal - band.sz.minVal) * r3);
                        const float rot = ph + simT * (r4 - 0.5f) * 1.6f;
                        const float ca = std::cos(rot);
                        const float sa = std::sin(rot);
                        const float rx = camRight[0] * ca + camUp[0] * sa;
                        const float ry = camRight[1] * ca + camUp[1] * sa;
                        const float rz = camRight[2] * ca + camUp[2] * sa;
                        const float ux = -camRight[0] * sa + camUp[0] * ca;
                        const float uy = -camRight[1] * sa + camUp[1] * ca;
                        const float uz = -camRight[2] * sa + camUp[2] * ca;

                        const float p0[3] = {wx - rx * halfSz - ux * halfSz, wy - ry * halfSz - uy * halfSz, wz - rz * halfSz - uz * halfSz};
                        const float p1[3] = {wx + rx * halfSz - ux * halfSz, wy + ry * halfSz - uy * halfSz, wz + rz * halfSz - uz * halfSz};
                        const float p2[3] = {wx + rx * halfSz + ux * halfSz, wy + ry * halfSz + uy * halfSz, wz + rz * halfSz + uz * halfSz};
                        const float p3[3] = {wx - rx * halfSz + ux * halfSz, wy - ry * halfSz + uy * halfSz, wz - rz * halfSz + uz * halfSz};
                        const float col4[4] = {col[0], col[1], col[2], a};
                        const uint32_t cellIdx =
                            static_cast<uint32_t>(std::floor(r5 * static_cast<float>(totalCells))) % totalCells;
                        PushQuadVerts(vertScratch_, p0, p1, p2, p3, col4, static_cast<float>(cellIdx), 0.0f, 0.0f, rot);
                        ++frameWeatherDrawn;
                    }
                }
                const std::string& flakeTex = spec.flakeTex.empty()
                    ? std::string("vfx_weather_snow_sheet")
                    : spec.flakeTex;
                submitWeatherBatch(flakeTex, gridCols, gridRows, spec.softFadeDist, vertScratch_);
            }
        }
    }

    unbindAll();

    // --- PASS 2: Quarter-Res R16G16_FLOAT Heat / Shockwave Distortion ---
    bool hadDistortionDraw = false;
    uint64_t frameDistortDrawn = 0u;
    if (wantDistort) {
        ctx->ClearRenderTargetView(distortRt_.rtv, zeroColor);

        D3D11_VIEWPORT qVp{};
        qVp.TopLeftX = static_cast<float>(vpX) * (static_cast<float>(distortRt_.width) / static_cast<float>(input.rtWidth));
        qVp.TopLeftY = static_cast<float>(vpY) * (static_cast<float>(distortRt_.height) / static_cast<float>(input.rtHeight));
        qVp.Width = std::max(1.0f, static_cast<float>(vpW) * (static_cast<float>(distortRt_.width) / static_cast<float>(input.rtWidth)));
        qVp.Height = std::max(1.0f, static_cast<float>(vpH) * (static_cast<float>(distortRt_.height) / static_cast<float>(input.rtHeight)));
        qVp.MinDepth = 0.0f;
        qVp.MaxDepth = 1.0f;

        ctx->OMSetRenderTargets(1u, &distortRt_.rtv, nullptr);
        ctx->RSSetViewports(1u, &qVp);
        ctx->RSSetState(rsNoCull_);
        ctx->OMSetDepthStencilState(dssDepthDisabled_, 0u);
        ctx->OMSetBlendState(bsDistortAdd_, blendFactor, 0xFFFFFFFFu);
        ctx->IASetInputLayout(vfxInputLayout_);
        ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
        ctx->VSSetShader(vfxVs_, nullptr, 0u);
        ctx->PSSetShader(distortPs_, nullptr, 0u);
        ctx->VSSetConstantBuffers(0u, 1u, &frameCb_);
        ctx->PSSetConstantBuffers(1u, 1u, &drawCb_);
        ctx->PSSetSamplers(0u, 1u, &sampLinearClamp_);

        for (uint32_t pi = 0u; pi < kVfxMaxDistortionRings; ++pi) {
            const VfxParticle& p = distortionRings_[pi];
            if (!p.active || p.presetIndex >= presets_.size()) continue;
            const VfxPresetSpec& preset = presets_[p.presetIndex];
            if (p.layerIdx >= preset.layers.size()) continue;
            const VfxLayerSpec& layer = preset.layers[p.layerIdx];

            const float u = std::clamp(p.age / std::max(p.life, 1.0e-4f), 0.0f, 1.0f);
            const float halfSz = p.baseSize * layer.sizeOverLife.Eval(u, 1.0f) * 0.5f;
            const float al = layer.alphaOverLife.Eval(u, 1.0f);
            if (al <= 0.001f || halfSz <= 0.001f) continue;

            const float ca = std::cos(p.rot);
            const float sa = std::sin(p.rot);
            const float rx = camRight[0] * ca + camUp[0] * sa;
            const float ry = camRight[1] * ca + camUp[1] * sa;
            const float rz = camRight[2] * ca + camUp[2] * sa;
            const float ux = -camRight[0] * sa + camUp[0] * ca;
            const float uy = -camRight[1] * sa + camUp[1] * ca;
            const float uz = -camRight[2] * sa + camUp[2] * ca;

            const float p0[3] = {p.x - rx * halfSz - ux * halfSz, p.y - ry * halfSz - uy * halfSz, p.z - rz * halfSz - uz * halfSz};
            const float p1[3] = {p.x + rx * halfSz - ux * halfSz, p.y + ry * halfSz - uy * halfSz, p.z + rz * halfSz - uz * halfSz};
            const float p2[3] = {p.x + rx * halfSz + ux * halfSz, p.y + ry * halfSz + uy * halfSz, p.z + rz * halfSz + uz * halfSz};
            const float p3[3] = {p.x - rx * halfSz + ux * halfSz, p.y - ry * halfSz + uy * halfSz, p.z - rz * halfSz + uz * halfSz};
            const float col4[4] = {1.0f, 1.0f, 1.0f, al};

            vertScratch_.clear();
            PushQuadVerts(vertScratch_, p0, p1, p2, p3, col4, 0.0f, 0.0f, 0.0f, p.rot);

            uint32_t startVert = 0u;
            if (!UploadVertices(ctx, vertScratch_.data(), static_cast<uint32_t>(vertScratch_.size()), startVert)) {
                continue;
            }

            VfxDrawCb dcb{};
            dcb.gridAndBoost[0] = 1.0f;
            dcb.gridAndBoost[1] = 1.0f;
            dcb.gridAndBoost[2] = 0.0f;
            dcb.gridAndBoost[3] = layer.distortionStrength;
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(ctx->Map(drawCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped)) && mapped.pData) {
                std::memcpy(mapped.pData, &dcb, sizeof(dcb));
                ctx->Unmap(drawCb_, 0u);
            }

            const std::string& texStem = layer.albedoTex.empty() ? std::string("vfx_heat_distortion") : layer.albedoTex;
            ID3D11ShaderResourceView* dSrv = ResolveVfxTexture(input, texStem, false);
            ctx->PSSetShaderResources(0u, 1u, &dSrv);

            const UINT stride = static_cast<UINT>(sizeof(VfxVertex));
            const UINT offset = 0u;
            ctx->IASetVertexBuffers(0u, 1u, &vertexBuf_, &stride, &offset);
            ctx->Draw(static_cast<UINT>(vertScratch_.size()), startVert);
            hadDistortionDraw = true;
            ++frameDistortDrawn;
        }
        unbindAll();
    }

    // --- PASS 3: Half-Res 3-Level Dual-Filter Kawase Bloom (W/2 -> W/4 -> W/8 -> W/4 -> W/2) ---
    const bool runBloom = wantBloom && hadEmissiveDraw;
    if (runBloom) {
        auto runKawase = [&](
            ID3D11PixelShader* ps,
            ID3D11ShaderResourceView* srcSrv,
            uint32_t srcW,
            uint32_t srcH,
            const RenderTargetPair& dstRt
        ) {
            VfxPostCb pcb{};
            pcb.halfPixelBloom[0] = 0.5f / static_cast<float>(srcW);
            pcb.halfPixelBloom[1] = 0.5f / static_cast<float>(srcH);
            pcb.halfPixelBloom[2] = input.bloomStrength;
            pcb.halfPixelBloom[3] = 1.0f;

            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (SUCCEEDED(ctx->Map(postCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped)) && mapped.pData) {
                std::memcpy(mapped.pData, &pcb, sizeof(pcb));
                ctx->Unmap(postCb_, 0u);
            }

            D3D11_VIEWPORT kvp{};
            kvp.TopLeftX = 0.0f;
            kvp.TopLeftY = 0.0f;
            kvp.Width = static_cast<float>(dstRt.width);
            kvp.Height = static_cast<float>(dstRt.height);
            kvp.MinDepth = 0.0f;
            kvp.MaxDepth = 1.0f;

            ctx->OMSetRenderTargets(1u, &dstRt.rtv, nullptr);
            ctx->RSSetViewports(1u, &kvp);
            ctx->RSSetState(rsNoCull_);
            ctx->OMSetDepthStencilState(dssDepthDisabled_, 0u);
            ctx->OMSetBlendState(bsOpaque_, blendFactor, 0xFFFFFFFFu);
            ctx->IASetInputLayout(nullptr);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(fullscreenVs_, nullptr, 0u);
            ctx->PSSetShader(ps, nullptr, 0u);
            ctx->PSSetConstantBuffers(0u, 1u, &postCb_);
            ctx->PSSetSamplers(0u, 1u, &sampLinearClamp_);
            ctx->PSSetShaderResources(0u, 1u, &srcSrv);
            ctx->Draw(3u, 0u);
            unbindAll();
        };

        runKawase(kawaseDownPs_, emissiveRt_.srv, emissiveRt_.width, emissiveRt_.height, bloom2Rt_);
        runKawase(kawaseDownPs_, bloom2Rt_.srv,   bloom2Rt_.width,   bloom2Rt_.height,   bloom4Rt_);
        runKawase(kawaseDownPs_, bloom4Rt_.srv,   bloom4Rt_.width,   bloom4Rt_.height,   bloom8Rt_);
        runKawase(kawaseUpPs_,   bloom8Rt_.srv,   bloom8Rt_.width,   bloom8Rt_.height,   bloom4Rt_);
        runKawase(kawaseUpPs_,   bloom4Rt_.srv,   bloom4Rt_.width,   bloom4Rt_.height,   bloom2Rt_);
        ++stats_.bloomPassesRendered;
    }

    // --- PASS 4: Apply Heat Distortion (via pre-FXAA scene copy) and/or Additive Bloom Composite ---
    if (hadDistortionDraw || runBloom) {
        const float invW = 1.0f / static_cast<float>(input.rtWidth);
        const float invH = 1.0f / static_cast<float>(input.rtHeight);
        const float minU = (static_cast<float>(vpX) + 0.5f) * invW;
        const float minV = (static_cast<float>(vpY) + 0.5f) * invH;
        const float maxU = std::max(minU, (static_cast<float>(vpX + vpW) - 0.5f) * invW);
        const float maxV = std::max(minV, (static_cast<float>(vpY + vpH) - 0.5f) * invH);

        VfxPostCb pcb{};
        pcb.halfPixelBloom[0] = 0.5f * invW;
        pcb.halfPixelBloom[1] = 0.5f * invH;
        pcb.halfPixelBloom[2] = input.bloomStrength;
        pcb.halfPixelBloom[3] = runBloom ? 1.0f : 0.0f;
        pcb.vpUvRect[0] = static_cast<float>(vpX) * invW;
        pcb.vpUvRect[1] = static_cast<float>(vpY) * invH;
        pcb.vpUvRect[2] = static_cast<float>(vpW) * invW;
        pcb.vpUvRect[3] = static_cast<float>(vpH) * invH;
        pcb.vpUvBounds[0] = minU;
        pcb.vpUvBounds[1] = minV;
        pcb.vpUvBounds[2] = maxU;
        pcb.vpUvBounds[3] = maxV;

        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (SUCCEEDED(ctx->Map(postCb_, 0u, D3D11_MAP_WRITE_DISCARD, 0u, &mapped)) && mapped.pData) {
            std::memcpy(mapped.pData, &pcb, sizeof(pcb));
            ctx->Unmap(postCb_, 0u);
        }

        if (hadDistortionDraw) {
            // Reuse pre-FXAA scene scratch copy for single-pass distortion + bloom composite
            ctx->CopySubresourceRegion(
                input.fxaaScratchTex, 0u, 0u, 0u, 0u, input.targetColorTex, 0u, nullptr
            );
            ctx->OMSetRenderTargets(1u, &input.targetRtv, nullptr);
            ctx->RSSetViewports(1u, &fullVp);
            ctx->RSSetState(rsNoCull_);
            ctx->OMSetDepthStencilState(dssDepthDisabled_, 0u);
            ctx->OMSetBlendState(bsOpaque_, blendFactor, 0xFFFFFFFFu);
            ctx->IASetInputLayout(nullptr);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(fullscreenVs_, nullptr, 0u);
            ctx->PSSetShader(compositePs_, nullptr, 0u);
            ctx->PSSetConstantBuffers(0u, 1u, &postCb_);
            ctx->PSSetSamplers(0u, 1u, &sampLinearClamp_);
            ID3D11ShaderResourceView* srvs[3] = {
                input.fxaaScratchSrv,
                runBloom ? bloom2Rt_.srv : fallbackWhiteSrv_,
                distortRt_.srv,
            };
            ctx->PSSetShaderResources(0u, 3u, srvs);
            ctx->Draw(3u, 0u);
            ++stats_.distortionPassesRendered;
        } else if (runBloom) {
            // Pure additive bloom composite onto mainColorRtv (zero full-res scene copy)
            ctx->OMSetRenderTargets(1u, &input.targetRtv, nullptr);
            ctx->RSSetViewports(1u, &fullVp);
            ctx->RSSetState(rsNoCull_);
            ctx->OMSetDepthStencilState(dssDepthDisabled_, 0u);
            ctx->OMSetBlendState(bsBloomAdd_, blendFactor, 0xFFFFFFFFu);
            ctx->IASetInputLayout(nullptr);
            ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
            ctx->VSSetShader(fullscreenVs_, nullptr, 0u);
            ctx->PSSetShader(bloomAddPs_, nullptr, 0u);
            ctx->PSSetConstantBuffers(0u, 1u, &postCb_);
            ctx->PSSetSamplers(0u, 1u, &sampLinearClamp_);
            ctx->PSSetShaderResources(0u, 1u, &bloom2Rt_.srv);
            ctx->Draw(3u, 0u);
        }
        unbindAll();
    }

    ++stats_.passesRendered;
    stats_.particlesRendered += frameParticlesDrawn;
    stats_.ribbonsRendered += frameRibbonsDrawn;
    stats_.distortionRingsRendered += frameDistortDrawn;
    stats_.weatherQuadsRendered += frameWeatherDrawn;
    if (frameWeatherDrawn > 0u) {
        ++stats_.weatherPassesRendered;
    }
    return true;
}

} // namespace bw::dx7
