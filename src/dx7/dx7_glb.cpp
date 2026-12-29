#include "dx7/dx7_glb.h"

#include "common/bw_logger.h"

#include <windows.h>

#include <algorithm>
#include <charconv>
#include <cmath>
#include <cstring>
#include <limits>
#include <utility>

namespace bw::dx7 {

namespace {

constexpr uint32_t kGlbMagic = 0x46546C67u;       // "glTF"
constexpr uint32_t kGlbVersion = 2u;
constexpr uint32_t kChunkTypeJson = 0x4E4F534Au;  // "JSON"
constexpr uint32_t kChunkTypeBin = 0x004E4942u;   // "BIN\0"

constexpr uint32_t kCompByte = 5120u;
constexpr uint32_t kCompUByte = 5121u;
constexpr uint32_t kCompShort = 5122u;
constexpr uint32_t kCompUShort = 5123u;
constexpr uint32_t kCompUInt = 5125u;
constexpr uint32_t kCompFloat = 5126u;

constexpr uint32_t kModeTriangles = 4u;
constexpr uint32_t kModeTriangleStrip = 5u;
constexpr uint32_t kModeTriangleFan = 6u;

constexpr uint32_t kJsonMaxDepth = 32u;
constexpr uint32_t kJsonMaxValues = 500000u;
constexpr uint32_t kMaxNodeDepth = 64u;
constexpr uint32_t kMaxTotalVertices = 2000000u;
constexpr uint32_t kMaxTotalIndices = 6000000u;

bool Fail(std::string* outError, const char* msg) {
    if (outError) {
        *outError = msg ? msg : "Unknown GLB error";
    }
    return false;
}

bool FailStr(std::string* outError, std::string msg) {
    if (outError) {
        *outError = std::move(msg);
    }
    return false;
}

uint32_t ReadU32Le(const uint8_t* ptr) noexcept {
    uint32_t v = 0u;
    std::memcpy(&v, ptr, sizeof(v));
    return v;
}

uint16_t ReadU16Le(const uint8_t* ptr) noexcept {
    uint16_t v = 0u;
    std::memcpy(&v, ptr, sizeof(v));
    return v;
}

float ReadF32Le(const uint8_t* ptr) noexcept {
    float v = 0.0f;
    std::memcpy(&v, ptr, sizeof(v));
    return v;
}

// ---------------------------------------------------------------------------
// Minimal Bounded Clean-Room JSON Parser (depth <= 32)
// ---------------------------------------------------------------------------

struct JsonValue {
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
    std::vector<JsonValue> arrVal;
    std::vector<std::pair<std::string, JsonValue>> objVal;

    const JsonValue* Find(const char* key) const noexcept {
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

class JsonParser final {
public:
    JsonParser(const char* data, size_t size) noexcept
        : data_(data), size_(size), pos_(0u), valueCount_(0u) {}

    bool Parse(JsonValue& outRoot, std::string& outErr) {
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
            if (c >= '0' && c <= '9') {
                d = static_cast<uint32_t>(c - '0');
            } else if (c >= 'a' && c <= 'f') {
                d = static_cast<uint32_t>(c - 'a' + 10);
            } else if (c >= 'A' && c <= 'F') {
                d = static_cast<uint32_t>(c - 'A' + 10);
            } else {
                return false;
            }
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
            outErr = "JSON: expected opening quote for string";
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
                                outErr = "JSON: missing low surrogate in unicode escape";
                                return false;
                            }
                            uint32_t low = 0u;
                            if (!ParseHex4(data_ + pos_ + 2u, low) || low < 0xDC00u || low > 0xDFFFu) {
                                outErr = "JSON: invalid low surrogate in unicode escape";
                                return false;
                            }
                            pos_ += 6u;
                            cp = 0x10000u + (((cp - 0xD800u) << 10u) | (low - 0xDC00u));
                        } else if (cp >= 0xDC00u && cp <= 0xDFFFu) {
                            outErr = "JSON: unexpected lone low surrogate";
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
            ++pos_;
            while (pos_ < size_ && data_[pos_] >= '0' && data_[pos_] <= '9') {
                ++pos_;
            }
        } else {
            outErr = "JSON: invalid number syntax";
            return false;
        }

        if (pos_ < size_ && data_[pos_] == '.') {
            ++pos_;
            if (pos_ >= size_ || data_[pos_] < '0' || data_[pos_] > '9') {
                outErr = "JSON: missing fractional digits in number";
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
                outErr = "JSON: missing exponent digits in number";
                return false;
            }
            while (pos_ < size_ && data_[pos_] >= '0' && data_[pos_] <= '9') {
                ++pos_;
            }
        }

        double parsed = 0.0;
        const char* const begin = data_ + start;
        const char* const end = data_ + pos_;
        const auto [ptr, ec] = std::from_chars(begin, end, parsed);
        if (ec != std::errc{} || ptr != end || !std::isfinite(parsed)) {
            outErr = "JSON: number out of finite double range";
            return false;
        }
        outNum = parsed;
        return true;
    }

    bool ParseValue(JsonValue& out, uint32_t depth, std::string& outErr) {
        if (++valueCount_ > kJsonMaxValues) {
            outErr = "JSON: value count limit exceeded";
            return false;
        }
        SkipWs();
        if (pos_ >= size_) {
            outErr = "JSON: unexpected end of input";
            return false;
        }

        const char c = data_[pos_];
        if (c == '{') {
            if (depth >= kJsonMaxDepth) {
                outErr = "JSON: maximum nesting depth exceeded";
                return false;
            }
            ++pos_;
            out = JsonValue{};
            out.type = JsonValue::Type::Object;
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
                    outErr = "JSON: expected ':' after object key";
                    return false;
                }
                ++pos_;
                JsonValue val;
                if (!ParseValue(val, depth + 1u, outErr)) {
                    return false;
                }
                out.objVal.emplace_back(std::move(key), std::move(val));
                SkipWs();
                if (pos_ >= size_) {
                    outErr = "JSON: unterminated object";
                    return false;
                }
                if (data_[pos_] == '}') {
                    ++pos_;
                    return true;
                }
                if (data_[pos_] != ',') {
                    outErr = "JSON: expected ',' or '}' in object";
                    return false;
                }
                ++pos_;
            }
        }
        if (c == '[') {
            if (depth >= kJsonMaxDepth) {
                outErr = "JSON: maximum nesting depth exceeded";
                return false;
            }
            ++pos_;
            out = JsonValue{};
            out.type = JsonValue::Type::Array;
            SkipWs();
            if (pos_ < size_ && data_[pos_] == ']') {
                ++pos_;
                return true;
            }
            while (true) {
                JsonValue elem;
                if (!ParseValue(elem, depth + 1u, outErr)) {
                    return false;
                }
                out.arrVal.push_back(std::move(elem));
                SkipWs();
                if (pos_ >= size_) {
                    outErr = "JSON: unterminated array";
                    return false;
                }
                if (data_[pos_] == ']') {
                    ++pos_;
                    return true;
                }
                if (data_[pos_] != ',') {
                    outErr = "JSON: expected ',' or ']' in array";
                    return false;
                }
                ++pos_;
            }
        }
        if (c == '"') {
            out = JsonValue{};
            out.type = JsonValue::Type::String;
            return ParseString(out.strVal, outErr);
        }
        if (c == 't') {
            if (size_ - pos_ < 4u || std::memcmp(data_ + pos_, "true", 4u) != 0) {
                outErr = "JSON: invalid token";
                return false;
            }
            pos_ += 4u;
            out = JsonValue{};
            out.type = JsonValue::Type::Bool;
            out.boolVal = true;
            return true;
        }
        if (c == 'f') {
            if (size_ - pos_ < 5u || std::memcmp(data_ + pos_, "false", 5u) != 0) {
                outErr = "JSON: invalid token";
                return false;
            }
            pos_ += 5u;
            out = JsonValue{};
            out.type = JsonValue::Type::Bool;
            out.boolVal = false;
            return true;
        }
        if (c == 'n') {
            if (size_ - pos_ < 4u || std::memcmp(data_ + pos_, "null", 4u) != 0) {
                outErr = "JSON: invalid token";
                return false;
            }
            pos_ += 4u;
            out = JsonValue{};
            out.type = JsonValue::Type::Null;
            return true;
        }
        if (c == '-' || (c >= '0' && c <= '9')) {
            out = JsonValue{};
            out.type = JsonValue::Type::Number;
            return ParseNumber(out.numVal, outErr);
        }

        outErr = "JSON: unexpected character";
        return false;
    }

    const char* data_;
    size_t size_;
    size_t pos_;
    uint32_t valueCount_;
};

bool TryGetU32(const JsonValue* v, uint32_t& out) noexcept {
    if (!v || v->type != JsonValue::Type::Number || !std::isfinite(v->numVal)) {
        return false;
    }
    if (v->numVal < 0.0 || v->numVal > 4294967295.0) {
        return false;
    }
    if (std::floor(v->numVal) != v->numVal) {
        return false;
    }
    out = static_cast<uint32_t>(v->numVal);
    return true;
}

bool TryGetF32(const JsonValue* v, float& out) noexcept {
    if (!v || v->type != JsonValue::Type::Number || !std::isfinite(v->numVal)) {
        return false;
    }
    const float f = static_cast<float>(v->numVal);
    if (!std::isfinite(f)) {
        return false;
    }
    out = f;
    return true;
}

// ---------------------------------------------------------------------------
// Column-Major 4x4 Math Helpers (matching glTF 2.0 specification directly)
// ---------------------------------------------------------------------------

struct Mat4Col {
    float c[16]; // column-major: element (row, col) is c[col * 4 + row]
};

Mat4Col MakeIdentityMat4() noexcept {
    Mat4Col m{};
    m.c[0] = 1.0f;
    m.c[5] = 1.0f;
    m.c[10] = 1.0f;
    m.c[15] = 1.0f;
    return m;
}

Mat4Col MulMat4(const Mat4Col& a, const Mat4Col& b) noexcept {
    Mat4Col out{};
    for (int col = 0; col < 4; ++col) {
        for (int row = 0; row < 4; ++row) {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k) {
                sum += a.c[k * 4 + row] * b.c[col * 4 + k];
            }
            out.c[col * 4 + row] = sum;
        }
    }
    return out;
}

Mat4Col MakeTrsMat4(const float t[3], const float q[4], const float s[3]) noexcept {
    const float x = q[0], y = q[1], z = q[2], w = q[3];
    const float xx = x * x, yy = y * y, zz = z * z;
    const float xy = x * y, xz = x * z, yz = y * z;
    const float wx = w * x, wy = w * y, wz = w * z;

    const float r00 = 1.0f - 2.0f * (yy + zz);
    const float r01 = 2.0f * (xy - wz);
    const float r02 = 2.0f * (xz + wy);

    const float r10 = 2.0f * (xy + wz);
    const float r11 = 1.0f - 2.0f * (xx + zz);
    const float r12 = 2.0f * (yz - wx);

    const float r20 = 2.0f * (xz - wy);
    const float r21 = 2.0f * (yz + wx);
    const float r22 = 1.0f - 2.0f * (xx + yy);

    Mat4Col m{};
    // Column 0 = R * (sx, 0, 0)
    m.c[0] = r00 * s[0];
    m.c[1] = r10 * s[0];
    m.c[2] = r20 * s[0];
    m.c[3] = 0.0f;
    // Column 1 = R * (0, sy, 0)
    m.c[4] = r01 * s[1];
    m.c[5] = r11 * s[1];
    m.c[6] = r21 * s[1];
    m.c[7] = 0.0f;
    // Column 2 = R * (0, 0, sz)
    m.c[8] = r02 * s[2];
    m.c[9] = r12 * s[2];
    m.c[10] = r22 * s[2];
    m.c[11] = 0.0f;
    // Column 3 = translation
    m.c[12] = t[0];
    m.c[13] = t[1];
    m.c[14] = t[2];
    m.c[15] = 1.0f;
    return m;
}

void TransformPoint(const Mat4Col& m, const float in[3], float out[3]) noexcept {
    const float x = in[0], y = in[1], z = in[2];
    out[0] = m.c[0] * x + m.c[4] * y + m.c[8] * z + m.c[12];
    out[1] = m.c[1] * x + m.c[5] * y + m.c[9] * z + m.c[13];
    out[2] = m.c[2] * x + m.c[6] * y + m.c[10] * z + m.c[14];
}

struct Mat3 {
    float r[3][3]; // row-major 3x3: v' = M * v
};

float ComputeUpper3x3DetAndNormalMat(const Mat4Col& m, Mat3& outNormalMat) noexcept {
    const float a00 = m.c[0], a01 = m.c[4], a02 = m.c[8];
    const float a10 = m.c[1], a11 = m.c[5], a12 = m.c[9];
    const float a20 = m.c[2], a21 = m.c[6], a22 = m.c[10];

    const float c00 =  (a11 * a22 - a12 * a21);
    const float c01 = -(a10 * a22 - a12 * a20);
    const float c02 =  (a10 * a21 - a11 * a20);

    const float c10 = -(a01 * a22 - a02 * a21);
    const float c11 =  (a00 * a22 - a02 * a20);
    const float c12 = -(a00 * a21 - a01 * a20);

    const float c20 =  (a01 * a12 - a02 * a11);
    const float c21 = -(a00 * a12 - a02 * a10);
    const float c22 =  (a00 * a11 - a01 * a10);

    const float det = a00 * c00 + a01 * c01 + a02 * c02;
    if (std::fabs(det) > 1.0e-12f) {
        const float invDet = 1.0f / det;
        // Inverse-transpose of A has entry (i, j) = cofactor(i, j) / det.
        outNormalMat.r[0][0] = c00 * invDet; outNormalMat.r[0][1] = c01 * invDet; outNormalMat.r[0][2] = c02 * invDet;
        outNormalMat.r[1][0] = c10 * invDet; outNormalMat.r[1][1] = c11 * invDet; outNormalMat.r[1][2] = c12 * invDet;
        outNormalMat.r[2][0] = c20 * invDet; outNormalMat.r[2][1] = c21 * invDet; outNormalMat.r[2][2] = c22 * invDet;
    } else {
        outNormalMat.r[0][0] = a00; outNormalMat.r[0][1] = a01; outNormalMat.r[0][2] = a02;
        outNormalMat.r[1][0] = a10; outNormalMat.r[1][1] = a11; outNormalMat.r[1][2] = a12;
        outNormalMat.r[2][0] = a20; outNormalMat.r[2][1] = a21; outNormalMat.r[2][2] = a22;
    }
    return det;
}

void TransformDir3(const Mat3& m, const float in[3], float out[3]) noexcept {
    const float x = in[0], y = in[1], z = in[2];
    out[0] = m.r[0][0] * x + m.r[0][1] * y + m.r[0][2] * z;
    out[1] = m.r[1][0] * x + m.r[1][1] * y + m.r[1][2] * z;
    out[2] = m.r[2][0] * x + m.r[2][1] * y + m.r[2][2] * z;
}

void ApplyUpAxis(GlbUpAxis upAxis, float v[3]) noexcept {
    if (upAxis == GlbUpAxis::GltfY) {
        const float y = v[1];
        const float z = v[2];
        v[1] = -z;
        v[2] = y;
    }
}

void NormalizeOrFallbackUp(float n[3]) noexcept {
    const float lenSq = n[0] * n[0] + n[1] * n[1] + n[2] * n[2];
    if (std::isfinite(lenSq) && lenSq > 1.0e-12f) {
        const float invLen = 1.0f / std::sqrt(lenSq);
        n[0] *= invLen;
        n[1] *= invLen;
        n[2] *= invLen;
    } else {
        n[0] = 0.0f;
        n[1] = 0.0f;
        n[2] = 1.0f;
    }
}

float SpatialHash01(float x, float y, float z) noexcept {
    const auto qx = static_cast<uint32_t>(static_cast<int32_t>(std::lround(x * 1000.0f)));
    const auto qy = static_cast<uint32_t>(static_cast<int32_t>(std::lround(y * 1000.0f)));
    const auto qz = static_cast<uint32_t>(static_cast<int32_t>(std::lround(z * 1000.0f)));
    uint32_t h = 2166136261u;
    auto mix = [&](uint32_t v) noexcept {
        h ^= (v & 0xFFu);         h *= 16777619u;
        h ^= ((v >> 8u) & 0xFFu); h *= 16777619u;
        h ^= ((v >> 16u) & 0xFFu); h *= 16777619u;
        h ^= ((v >> 24u) & 0xFFu); h *= 16777619u;
    };
    mix(qx);
    mix(qy);
    mix(qz);
    h ^= h >> 16u;
    h *= 0x7feb352du;
    h ^= h >> 15u;
    h *= 0x846ca68bu;
    h ^= h >> 16u;
    return static_cast<float>(h & 0x00FFFFFFu) / 16777215.0f;
}

// ---------------------------------------------------------------------------
// glTF Intermediate Structures
// ---------------------------------------------------------------------------

struct GltfBufferView {
    uint32_t buffer = 0u;
    uint32_t byteOffset = 0u;
    uint32_t byteLength = 0u;
    uint32_t byteStride = 0u;
};

struct GltfAccessor {
    uint32_t bufferView = 0u;
    uint32_t byteOffset = 0u;
    uint32_t componentType = 0u;
    uint32_t count = 0u;
    uint32_t numComponents = 0u;
    uint32_t elementSize = 0u;
    uint32_t stride = 0u;
    bool normalized = false;
};

struct GltfNode {
    int32_t meshIndex = -1;
    Mat4Col localMatrix = MakeIdentityMat4();
    std::vector<uint32_t> children;
};

struct BakedBucket {
    std::vector<InstancedMeshVertex> vertices;
    std::vector<uint8_t> hasColor0;
    std::vector<uint32_t> indices;
};

uint32_t ComponentByteSize(uint32_t compType) noexcept {
    switch (compType) {
        case kCompByte:
        case kCompUByte:  return 1u;
        case kCompShort:
        case kCompUShort: return 2u;
        case kCompUInt:
        case kCompFloat:  return 4u;
        default:          return 0u;
    }
}

uint32_t AccessorTypeComponents(const std::string& typeStr) noexcept {
    if (typeStr == "SCALAR") return 1u;
    if (typeStr == "VEC2")   return 2u;
    if (typeStr == "VEC3")   return 3u;
    if (typeStr == "VEC4")   return 4u;
    if (typeStr == "MAT2")   return 4u;
    if (typeStr == "MAT3")   return 9u;
    if (typeStr == "MAT4")   return 16u;
    return 0u;
}

const uint8_t* AccessorElementPtr(
    const uint8_t* binData,
    const std::vector<GltfBufferView>& bvs,
    const GltfAccessor& acc,
    uint32_t index
) noexcept {
    const GltfBufferView& bv = bvs[acc.bufferView];
    const size_t offset = static_cast<size_t>(bv.byteOffset) +
                          static_cast<size_t>(acc.byteOffset) +
                          static_cast<size_t>(index) * static_cast<size_t>(acc.stride);
    return binData + offset;
}

bool ReadNormalizedComponent(const uint8_t* ptr, uint32_t compType, uint32_t compIdx, float& outVal) noexcept {
    if (compType == kCompFloat) {
        const float v = ReadF32Le(ptr + compIdx * 4u);
        if (!std::isfinite(v)) {
            return false;
        }
        outVal = v;
        return true;
    }
    if (compType == kCompUByte) {
        outVal = static_cast<float>(ptr[compIdx]) / 255.0f;
        return true;
    }
    if (compType == kCompUShort) {
        outVal = static_cast<float>(ReadU16Le(ptr + compIdx * 2u)) / 65535.0f;
        return true;
    }
    return false;
}

bool DetectNodeCyclesDfs(
    uint32_t nodeIdx,
    const std::vector<GltfNode>& nodes,
    std::vector<uint8_t>& state,
    uint32_t depth
) noexcept {
    if (depth > kMaxNodeDepth) {
        return true;
    }
    state[nodeIdx] = 1u; // visiting
    for (uint32_t child : nodes[nodeIdx].children) {
        if (state[child] == 1u) {
            return true;
        }
        if (state[child] == 0u) {
            if (DetectNodeCyclesDfs(child, nodes, state, depth + 1u)) {
                return true;
            }
        }
    }
    state[nodeIdx] = 2u; // done
    return false;
}

} // namespace

bool LoadGlbFromMemory(
    const uint8_t* data,
    size_t size,
    GlbUpAxis upAxis,
    GlbMeshData& outMesh,
    std::string* outError
) {
    outMesh = {};
    if (outError) {
        outError->clear();
    }

    if (!data || size < 12u) {
        return Fail(outError, "GLB: input buffer is null or smaller than 12-byte header");
    }
    if (size > kGlbMaxFileBytes) {
        return Fail(outError, "GLB: input exceeds 32 MB size cap");
    }

    const uint32_t magic = ReadU32Le(data + 0u);
    const uint32_t version = ReadU32Le(data + 4u);
    const uint32_t declaredLength = ReadU32Le(data + 8u);

    if (magic != kGlbMagic) {
        return Fail(outError, "GLB: invalid magic header (expected 'glTF')");
    }
    if (version != kGlbVersion) {
        return Fail(outError, "GLB: unsupported version (expected 2)");
    }
    if (static_cast<size_t>(declaredLength) != size) {
        return Fail(outError, "GLB: header length does not match buffer size");
    }

    const uint8_t* jsonChunkData = nullptr;
    size_t jsonChunkLen = 0u;
    const uint8_t* binChunkData = nullptr;
    size_t binChunkLen = 0u;
    bool sawJson = false;
    bool sawBin = false;

    size_t offset = 12u;
    while (offset < size) {
        if (size - offset < 8u) {
            return Fail(outError, "GLB: truncated chunk header");
        }
        const uint32_t chunkLen = ReadU32Le(data + offset);
        const uint32_t chunkType = ReadU32Le(data + offset + 4u);
        offset += 8u;

        if (static_cast<size_t>(chunkLen) > size - offset) {
            return Fail(outError, "GLB: chunk length exceeds file bounds");
        }

        if (!sawJson) {
            if (chunkType != kChunkTypeJson || chunkLen == 0u) {
                return Fail(outError, "GLB: first chunk must be non-empty JSON");
            }
            jsonChunkData = data + offset;
            jsonChunkLen = static_cast<size_t>(chunkLen);
            sawJson = true;
        } else if (chunkType == kChunkTypeJson) {
            return Fail(outError, "GLB: duplicate JSON chunk");
        } else if (chunkType == kChunkTypeBin) {
            if (sawBin) {
                return Fail(outError, "GLB: duplicate BIN chunk");
            }
            binChunkData = data + offset;
            binChunkLen = static_cast<size_t>(chunkLen);
            sawBin = true;
        }
        offset += static_cast<size_t>(chunkLen);
    }

    if (!sawJson) {
        return Fail(outError, "GLB: missing JSON chunk");
    }

    JsonValue root;
    {
        std::string jsonErr;
        JsonParser parser(reinterpret_cast<const char*>(jsonChunkData), jsonChunkLen);
        if (!parser.Parse(root, jsonErr)) {
            return FailStr(outError, std::move(jsonErr));
        }
        if (root.type != JsonValue::Type::Object) {
            return Fail(outError, "GLB: JSON root must be an object");
        }
    }

    // -----------------------------------------------------------------------
    // 1. Validate buffers (buffer 0 maps to BIN chunk)
    // -----------------------------------------------------------------------
    size_t buffer0Size = binChunkLen;
    bool buffer0HasExternalUri = false;
    uint32_t bufferCount = sawBin ? 1u : 0u;
    if (const JsonValue* buffersVal = root.Find("buffers")) {
        if (buffersVal->type != JsonValue::Type::Array) {
            return Fail(outError, "GLB: 'buffers' must be an array");
        }
        bufferCount = static_cast<uint32_t>(buffersVal->arrVal.size());
        if (!buffersVal->arrVal.empty()) {
            const JsonValue& b0 = buffersVal->arrVal[0];
            if (b0.type != JsonValue::Type::Object) {
                return Fail(outError, "GLB: buffers[0] must be an object");
            }
            if (const JsonValue* uriVal = b0.Find("uri")) {
                if (uriVal->type == JsonValue::Type::String && !uriVal->strVal.empty()) {
                    buffer0HasExternalUri = true;
                }
            }
            uint32_t declaredByteLen = 0u;
            if (!TryGetU32(b0.Find("byteLength"), declaredByteLen)) {
                return Fail(outError, "GLB: buffers[0].byteLength missing or invalid");
            }
            if (!buffer0HasExternalUri) {
                if (!sawBin || static_cast<size_t>(declaredByteLen) > binChunkLen) {
                    return Fail(outError, "GLB: buffers[0].byteLength exceeds BIN chunk size");
                }
                buffer0Size = static_cast<size_t>(declaredByteLen);
            }
        }
    }

    // -----------------------------------------------------------------------
    // 2. Validate bufferViews
    // -----------------------------------------------------------------------
    std::vector<GltfBufferView> bufferViews;
    if (const JsonValue* bvsVal = root.Find("bufferViews")) {
        if (bvsVal->type != JsonValue::Type::Array) {
            return Fail(outError, "GLB: 'bufferViews' must be an array");
        }
        bufferViews.reserve(bvsVal->arrVal.size());
        for (const JsonValue& bvObj : bvsVal->arrVal) {
            if (bvObj.type != JsonValue::Type::Object) {
                return Fail(outError, "GLB: bufferView entry must be an object");
            }
            GltfBufferView bv{};
            if (!TryGetU32(bvObj.Find("buffer"), bv.buffer) || bv.buffer >= bufferCount) {
                return Fail(outError, "GLB: bufferView.buffer out of range");
            }
            if (bv.buffer != 0u || !sawBin || buffer0HasExternalUri) {
                return Fail(outError, "GLB: only embedded BIN buffer 0 is supported");
            }
            if (const JsonValue* offVal = bvObj.Find("byteOffset")) {
                if (!TryGetU32(offVal, bv.byteOffset)) {
                    return Fail(outError, "GLB: invalid bufferView.byteOffset");
                }
            }
            if (!TryGetU32(bvObj.Find("byteLength"), bv.byteLength) || bv.byteLength == 0u) {
                return Fail(outError, "GLB: invalid bufferView.byteLength");
            }
            if (const JsonValue* strideVal = bvObj.Find("byteStride")) {
                if (!TryGetU32(strideVal, bv.byteStride) || bv.byteStride < 4u || bv.byteStride > 252u) {
                    return Fail(outError, "GLB: invalid bufferView.byteStride");
                }
            }
            if (static_cast<size_t>(bv.byteOffset) > buffer0Size ||
                static_cast<size_t>(bv.byteLength) > buffer0Size - static_cast<size_t>(bv.byteOffset)) {
                return Fail(outError, "GLB: bufferView range exceeds BIN buffer bounds");
            }
            bufferViews.push_back(bv);
        }
    }

    // -----------------------------------------------------------------------
    // 3. Validate accessors
    // -----------------------------------------------------------------------
    std::vector<GltfAccessor> accessors;
    if (const JsonValue* accsVal = root.Find("accessors")) {
        if (accsVal->type != JsonValue::Type::Array) {
            return Fail(outError, "GLB: 'accessors' must be an array");
        }
        accessors.reserve(accsVal->arrVal.size());
        for (const JsonValue& accObj : accsVal->arrVal) {
            if (accObj.type != JsonValue::Type::Object) {
                return Fail(outError, "GLB: accessor entry must be an object");
            }
            if (accObj.Find("sparse") != nullptr) {
                return Fail(outError, "GLB: sparse accessors are not supported");
            }
            GltfAccessor acc{};
            if (!TryGetU32(accObj.Find("bufferView"), acc.bufferView) ||
                acc.bufferView >= bufferViews.size()) {
                return Fail(outError, "GLB: accessor.bufferView missing or out of range");
            }
            if (const JsonValue* offVal = accObj.Find("byteOffset")) {
                if (!TryGetU32(offVal, acc.byteOffset)) {
                    return Fail(outError, "GLB: invalid accessor.byteOffset");
                }
            }
            if (!TryGetU32(accObj.Find("componentType"), acc.componentType)) {
                return Fail(outError, "GLB: missing or invalid accessor.componentType");
            }
            const uint32_t compSize = ComponentByteSize(acc.componentType);
            if (compSize == 0u) {
                return Fail(outError, "GLB: unsupported accessor.componentType");
            }
            if (!TryGetU32(accObj.Find("count"), acc.count) ||
                acc.count == 0u ||
                acc.count > kMaxTotalIndices) {
                return Fail(outError, "GLB: invalid accessor.count");
            }
            const JsonValue* typeVal = accObj.Find("type");
            if (!typeVal || typeVal->type != JsonValue::Type::String) {
                return Fail(outError, "GLB: missing accessor.type");
            }
            acc.numComponents = AccessorTypeComponents(typeVal->strVal);
            if (acc.numComponents == 0u) {
                return Fail(outError, "GLB: unsupported accessor.type");
            }
            if (const JsonValue* normVal = accObj.Find("normalized")) {
                if (normVal->type != JsonValue::Type::Bool) {
                    return Fail(outError, "GLB: invalid accessor.normalized");
                }
                acc.normalized = normVal->boolVal;
            }

            acc.elementSize = compSize * acc.numComponents;
            const GltfBufferView& bv = bufferViews[acc.bufferView];
            acc.stride = (bv.byteStride != 0u) ? bv.byteStride : acc.elementSize;
            if (acc.stride < acc.elementSize) {
                return Fail(outError, "GLB: bufferView.byteStride smaller than accessor element size");
            }

            const uint64_t requiredBytes =
                static_cast<uint64_t>(acc.byteOffset) +
                static_cast<uint64_t>(acc.count - 1u) * static_cast<uint64_t>(acc.stride) +
                static_cast<uint64_t>(acc.elementSize);
            if (acc.byteOffset > bv.byteLength || requiredBytes > static_cast<uint64_t>(bv.byteLength)) {
                return Fail(outError, "GLB: accessor range exceeds bufferView bounds");
            }
            accessors.push_back(acc);
        }
    }

    // -----------------------------------------------------------------------
    // 4. Extract embedded images & material baseColorTexture mappings
    // -----------------------------------------------------------------------
    std::vector<int32_t> imageToEmbedded;
    if (const JsonValue* imgsVal = root.Find("images")) {
        if (imgsVal->type != JsonValue::Type::Array) {
            return Fail(outError, "GLB: 'images' must be an array");
        }
        imageToEmbedded.assign(imgsVal->arrVal.size(), -1);
        for (size_t i = 0u; i < imgsVal->arrVal.size(); ++i) {
            const JsonValue& imgObj = imgsVal->arrVal[i];
            if (imgObj.type != JsonValue::Type::Object) {
                return Fail(outError, "GLB: image entry must be an object");
            }
            if (const JsonValue* bvIdxVal = imgObj.Find("bufferView")) {
                uint32_t bvIdx = 0u;
                if (!TryGetU32(bvIdxVal, bvIdx) || bvIdx >= bufferViews.size()) {
                    return Fail(outError, "GLB: image.bufferView out of range");
                }
                const GltfBufferView& bv = bufferViews[bvIdx];
                GlbEmbeddedImage img{};
                img.bytes.resize(bv.byteLength);
                std::memcpy(img.bytes.data(), binChunkData + bv.byteOffset, bv.byteLength);
                if (const JsonValue* mimeVal = imgObj.Find("mimeType")) {
                    if (mimeVal->type == JsonValue::Type::String) {
                        img.mimeType = mimeVal->strVal;
                    }
                }
                imageToEmbedded[i] = static_cast<int32_t>(outMesh.embeddedImages.size());
                outMesh.embeddedImages.push_back(std::move(img));
            }
        }
    }

    std::vector<int32_t> textureSources;
    if (const JsonValue* texsVal = root.Find("textures")) {
        if (texsVal->type != JsonValue::Type::Array) {
            return Fail(outError, "GLB: 'textures' must be an array");
        }
        textureSources.assign(texsVal->arrVal.size(), -1);
        for (size_t i = 0u; i < texsVal->arrVal.size(); ++i) {
            const JsonValue& texObj = texsVal->arrVal[i];
            if (texObj.type != JsonValue::Type::Object) {
                return Fail(outError, "GLB: texture entry must be an object");
            }
            if (const JsonValue* srcVal = texObj.Find("source")) {
                uint32_t imgIdx = 0u;
                if (!TryGetU32(srcVal, imgIdx) || imgIdx >= imageToEmbedded.size()) {
                    return Fail(outError, "GLB: texture.source out of range");
                }
                textureSources[i] = static_cast<int32_t>(imgIdx);
            }
        }
    }

    uint32_t materialCount = 0u;
    if (const JsonValue* matsVal = root.Find("materials")) {
        if (matsVal->type != JsonValue::Type::Array) {
            return Fail(outError, "GLB: 'materials' must be an array");
        }
        materialCount = static_cast<uint32_t>(matsVal->arrVal.size());
        const size_t mappedMats = std::min<size_t>(matsVal->arrVal.size(), kGlbMaxMaterials);
        for (size_t m = 0u; m < mappedMats; ++m) {
            const JsonValue& matObj = matsVal->arrVal[m];
            if (matObj.type != JsonValue::Type::Object) {
                return Fail(outError, "GLB: material entry must be an object");
            }
            const JsonValue* pbr = matObj.Find("pbrMetallicRoughness");
            if (pbr && pbr->type == JsonValue::Type::Object) {
                const JsonValue* bct = pbr->Find("baseColorTexture");
                if (bct && bct->type == JsonValue::Type::Object) {
                    uint32_t texIdx = 0u;
                    if (!TryGetU32(bct->Find("index"), texIdx) || texIdx >= textureSources.size()) {
                        return Fail(outError, "GLB: baseColorTexture.index out of range");
                    }
                    const int32_t imgIdx = textureSources[texIdx];
                    if (imgIdx >= 0 && static_cast<size_t>(imgIdx) < imageToEmbedded.size()) {
                        outMesh.materialBaseColorImageIndex[m] = imageToEmbedded[static_cast<size_t>(imgIdx)];
                    }
                }
            }
        }
    }

    // -----------------------------------------------------------------------
    // 5. Validate meshes array presence
    // -----------------------------------------------------------------------
    const JsonValue* meshesVal = root.Find("meshes");
    if (!meshesVal || meshesVal->type != JsonValue::Type::Array || meshesVal->arrVal.empty()) {
        return Fail(outError, "GLB: missing or empty 'meshes' array");
    }
    const uint32_t meshCount = static_cast<uint32_t>(meshesVal->arrVal.size());

    // -----------------------------------------------------------------------
    // 6. Parse nodes & run full cycle detection
    // -----------------------------------------------------------------------
    std::vector<GltfNode> nodes;
    std::vector<uint32_t> nodeInDegree;
    if (const JsonValue* nodesVal = root.Find("nodes")) {
        if (nodesVal->type != JsonValue::Type::Array) {
            return Fail(outError, "GLB: 'nodes' must be an array");
        }
        nodes.resize(nodesVal->arrVal.size());
        nodeInDegree.assign(nodesVal->arrVal.size(), 0u);

        for (size_t i = 0u; i < nodesVal->arrVal.size(); ++i) {
            const JsonValue& nodeObj = nodesVal->arrVal[i];
            if (nodeObj.type != JsonValue::Type::Object) {
                return Fail(outError, "GLB: node entry must be an object");
            }
            GltfNode& n = nodes[i];

            if (const JsonValue* meshVal = nodeObj.Find("mesh")) {
                uint32_t meshIdx = 0u;
                if (!TryGetU32(meshVal, meshIdx) || meshIdx >= meshCount) {
                    return Fail(outError, "GLB: node.mesh out of range");
                }
                n.meshIndex = static_cast<int32_t>(meshIdx);
            }

            if (const JsonValue* childrenVal = nodeObj.Find("children")) {
                if (childrenVal->type != JsonValue::Type::Array) {
                    return Fail(outError, "GLB: node.children must be an array");
                }
                n.children.reserve(childrenVal->arrVal.size());
                for (const JsonValue& childVal : childrenVal->arrVal) {
                    uint32_t childIdx = 0u;
                    if (!TryGetU32(&childVal, childIdx) || childIdx >= nodes.size()) {
                        return Fail(outError, "GLB: node.children index out of range");
                    }
                    if (nodeInDegree[childIdx] >= 1u) {
                        return Fail(outError, "GLB: non-tree node hierarchy (node has multiple parents)");
                    }
                    n.children.push_back(childIdx);
                    ++nodeInDegree[childIdx];
                }
            }

            if (const JsonValue* matVal = nodeObj.Find("matrix")) {
                if (matVal->type != JsonValue::Type::Array || matVal->arrVal.size() != 16u) {
                    return Fail(outError, "GLB: node.matrix must be a 16-float array");
                }
                for (size_t k = 0u; k < 16u; ++k) {
                    if (!TryGetF32(&matVal->arrVal[k], n.localMatrix.c[k])) {
                        return Fail(outError, "GLB: invalid float in node.matrix");
                    }
                }
            } else {
                float t[3] = {0.0f, 0.0f, 0.0f};
                float q[4] = {0.0f, 0.0f, 0.0f, 1.0f};
                float s[3] = {1.0f, 1.0f, 1.0f};

                if (const JsonValue* tVal = nodeObj.Find("translation")) {
                    if (tVal->type != JsonValue::Type::Array || tVal->arrVal.size() != 3u) {
                        return Fail(outError, "GLB: node.translation must be a 3-float array");
                    }
                    for (int k = 0; k < 3; ++k) {
                        if (!TryGetF32(&tVal->arrVal[static_cast<size_t>(k)], t[k])) {
                            return Fail(outError, "GLB: invalid float in node.translation");
                        }
                    }
                }
                if (const JsonValue* rVal = nodeObj.Find("rotation")) {
                    if (rVal->type != JsonValue::Type::Array || rVal->arrVal.size() != 4u) {
                        return Fail(outError, "GLB: node.rotation must be a 4-float quaternion");
                    }
                    for (int k = 0; k < 4; ++k) {
                        if (!TryGetF32(&rVal->arrVal[static_cast<size_t>(k)], q[k])) {
                            return Fail(outError, "GLB: invalid float in node.rotation");
                        }
                    }
                    const float qLenSq = q[0] * q[0] + q[1] * q[1] + q[2] * q[2] + q[3] * q[3];
                    if (!std::isfinite(qLenSq) || qLenSq <= 1.0e-12f) {
                        return Fail(outError, "GLB: degenerate quaternion in node.rotation");
                    }
                    const float invQLen = 1.0f / std::sqrt(qLenSq);
                    for (int k = 0; k < 4; ++k) {
                        q[k] *= invQLen;
                    }
                }
                if (const JsonValue* sVal = nodeObj.Find("scale")) {
                    if (sVal->type != JsonValue::Type::Array || sVal->arrVal.size() != 3u) {
                        return Fail(outError, "GLB: node.scale must be a 3-float array");
                    }
                    for (int k = 0; k < 3; ++k) {
                        if (!TryGetF32(&sVal->arrVal[static_cast<size_t>(k)], s[k])) {
                            return Fail(outError, "GLB: invalid float in node.scale");
                        }
                    }
                }
                n.localMatrix = MakeTrsMat4(t, q, s);
            }
        }

        std::vector<uint8_t> visitState(nodes.size(), 0u);
        for (size_t i = 0u; i < nodes.size(); ++i) {
            if (visitState[i] == 0u) {
                if (DetectNodeCyclesDfs(static_cast<uint32_t>(i), nodes, visitState, 0u)) {
                    return Fail(outError, "GLB: cycle or excessive depth detected in node hierarchy");
                }
            }
        }
    }

    // -----------------------------------------------------------------------
    // 7. Bake mesh primitives into material buckets (0..3)
    // -----------------------------------------------------------------------
    std::array<BakedBucket, kGlbMaxMaterials> buckets{};
    uint64_t totalVerts = 0u;
    uint64_t totalIndices = 0u;
    bool warnedMaterialClamp = false;

    auto bakeMesh = [&](uint32_t meshIdx, const Mat4Col& worldMat) -> bool {
        const JsonValue& meshObj = meshesVal->arrVal[meshIdx];
        if (meshObj.type != JsonValue::Type::Object) {
            return Fail(outError, "GLB: mesh entry must be an object");
        }
        const JsonValue* primsVal = meshObj.Find("primitives");
        if (!primsVal || primsVal->type != JsonValue::Type::Array || primsVal->arrVal.empty()) {
            return Fail(outError, "GLB: mesh has missing or empty primitives array");
        }

        Mat3 normalMat{};
        const float det3 = ComputeUpper3x3DetAndNormalMat(worldMat, normalMat);
        const bool flipWinding = (det3 < 0.0f);

        for (const JsonValue& primObj : primsVal->arrVal) {
            if (primObj.type != JsonValue::Type::Object) {
                return Fail(outError, "GLB: primitive entry must be an object");
            }

            uint32_t mode = kModeTriangles;
            if (const JsonValue* modeVal = primObj.Find("mode")) {
                if (!TryGetU32(modeVal, mode)) {
                    return Fail(outError, "GLB: invalid primitive.mode");
                }
            }
            if (mode != kModeTriangles && mode != kModeTriangleStrip && mode != kModeTriangleFan) {
                return Fail(outError, "GLB: unsupported primitive topology mode");
            }

            uint32_t matIdx = 0u;
            if (const JsonValue* matIdxVal = primObj.Find("material")) {
                if (!TryGetU32(matIdxVal, matIdx)) {
                    return Fail(outError, "GLB: invalid primitive.material index");
                }
                if (materialCount == 0u || matIdx >= materialCount) {
                    return Fail(outError, "GLB: primitive.material index out of range");
                }
                if (matIdx >= kGlbMaxMaterials) {
                    if (!warnedMaterialClamp) {
                        warnedMaterialClamp = true;
                        BW_LOG_WARN("GLB: clamping material index %u to %u (max 4 materials per mesh)",
                                    static_cast<unsigned>(matIdx),
                                    static_cast<unsigned>(kGlbMaxMaterials - 1u));
                    }
                    matIdx = kGlbMaxMaterials - 1u;
                }
            }

            const JsonValue* attrsVal = primObj.Find("attributes");
            if (!attrsVal || attrsVal->type != JsonValue::Type::Object) {
                return Fail(outError, "GLB: primitive missing 'attributes' object");
            }

            uint32_t posAccIdx = 0u;
            if (!TryGetU32(attrsVal->Find("POSITION"), posAccIdx) || posAccIdx >= accessors.size()) {
                return Fail(outError, "GLB: primitive missing or invalid POSITION accessor");
            }
            const GltfAccessor& posAcc = accessors[posAccIdx];
            if (posAcc.componentType != kCompFloat || posAcc.numComponents != 3u) {
                return Fail(outError, "GLB: POSITION accessor must be VEC3 FLOAT");
            }
            const uint32_t vertCount = posAcc.count;

            const GltfAccessor* normAcc = nullptr;
            if (const JsonValue* nVal = attrsVal->Find("NORMAL")) {
                uint32_t idx = 0u;
                if (!TryGetU32(nVal, idx) || idx >= accessors.size()) {
                    return Fail(outError, "GLB: invalid NORMAL accessor index");
                }
                normAcc = &accessors[idx];
                if (normAcc->componentType != kCompFloat || normAcc->numComponents != 3u ||
                    normAcc->count != vertCount) {
                    return Fail(outError, "GLB: NORMAL accessor must be VEC3 FLOAT matching POSITION count");
                }
            }

            const GltfAccessor* uvAcc = nullptr;
            if (const JsonValue* uvVal = attrsVal->Find("TEXCOORD_0")) {
                uint32_t idx = 0u;
                if (!TryGetU32(uvVal, idx) || idx >= accessors.size()) {
                    return Fail(outError, "GLB: invalid TEXCOORD_0 accessor index");
                }
                uvAcc = &accessors[idx];
                const bool okComp = (uvAcc->componentType == kCompFloat) ||
                                    (uvAcc->componentType == kCompUByte) ||
                                    (uvAcc->componentType == kCompUShort);
                if (!okComp || uvAcc->numComponents != 2u || uvAcc->count != vertCount) {
                    return Fail(outError, "GLB: TEXCOORD_0 accessor must be VEC2 matching POSITION count");
                }
            }

            const GltfAccessor* colAcc = nullptr;
            if (const JsonValue* cVal = attrsVal->Find("COLOR_0")) {
                uint32_t idx = 0u;
                if (!TryGetU32(cVal, idx) || idx >= accessors.size()) {
                    return Fail(outError, "GLB: invalid COLOR_0 accessor index");
                }
                colAcc = &accessors[idx];
                const bool okComp = (colAcc->componentType == kCompFloat) ||
                                    (colAcc->componentType == kCompUByte) ||
                                    (colAcc->componentType == kCompUShort);
                const bool okType = (colAcc->numComponents == 3u || colAcc->numComponents == 4u);
                if (!okComp || !okType || colAcc->count != vertCount) {
                    return Fail(outError, "GLB: COLOR_0 accessor must be VEC3/VEC4 FLOAT/UBYTE/USHORT matching POSITION count");
                }
            }

            // Read and validate raw indices, then expand topology to triangles.
            std::vector<uint32_t> rawIndices;
            if (const JsonValue* idxVal = primObj.Find("indices")) {
                uint32_t idxAccIdx = 0u;
                if (!TryGetU32(idxVal, idxAccIdx) || idxAccIdx >= accessors.size()) {
                    return Fail(outError, "GLB: invalid primitive.indices accessor index");
                }
                const GltfAccessor& idxAcc = accessors[idxAccIdx];
                const bool okComp = (idxAcc.componentType == kCompUByte) ||
                                    (idxAcc.componentType == kCompUShort) ||
                                    (idxAcc.componentType == kCompUInt);
                if (!okComp || idxAcc.numComponents != 1u) {
                    return Fail(outError, "GLB: indices accessor must be SCALAR UNSIGNED_BYTE/SHORT/INT");
                }
                rawIndices.resize(idxAcc.count);
                for (uint32_t i = 0u; i < idxAcc.count; ++i) {
                    const uint8_t* p = AccessorElementPtr(binChunkData, bufferViews, idxAcc, i);
                    uint32_t vIdx = 0u;
                    if (idxAcc.componentType == kCompUByte) {
                        vIdx = p[0];
                    } else if (idxAcc.componentType == kCompUShort) {
                        vIdx = ReadU16Le(p);
                    } else {
                        vIdx = ReadU32Le(p);
                    }
                    if (vIdx >= vertCount) {
                        return Fail(outError, "GLB: triangle index out of bounds for primitive vertex count");
                    }
                    rawIndices[i] = vIdx;
                }
            } else {
                rawIndices.resize(vertCount);
                for (uint32_t i = 0u; i < vertCount; ++i) {
                    rawIndices[i] = i;
                }
            }

            std::vector<uint32_t> triIndices;
            if (mode == kModeTriangles) {
                if (rawIndices.size() < 3u || (rawIndices.size() % 3u) != 0u) {
                    return Fail(outError, "GLB: TRIANGLES primitive index count must be a non-zero multiple of 3");
                }
                triIndices = std::move(rawIndices);
            } else if (mode == kModeTriangleStrip) {
                if (rawIndices.size() < 3u) {
                    return Fail(outError, "GLB: TRIANGLE_STRIP requires at least 3 indices");
                }
                triIndices.reserve((rawIndices.size() - 2u) * 3u);
                for (size_t i = 0u; i + 2u < rawIndices.size(); ++i) {
                    if ((i & 1u) == 0u) {
                        triIndices.push_back(rawIndices[i]);
                        triIndices.push_back(rawIndices[i + 1u]);
                        triIndices.push_back(rawIndices[i + 2u]);
                    } else {
                        triIndices.push_back(rawIndices[i + 1u]);
                        triIndices.push_back(rawIndices[i]);
                        triIndices.push_back(rawIndices[i + 2u]);
                    }
                }
            } else { // TRIANGLE_FAN
                if (rawIndices.size() < 3u) {
                    return Fail(outError, "GLB: TRIANGLE_FAN requires at least 3 indices");
                }
                triIndices.reserve((rawIndices.size() - 2u) * 3u);
                for (size_t i = 1u; i + 1u < rawIndices.size(); ++i) {
                    triIndices.push_back(rawIndices[0]);
                    triIndices.push_back(rawIndices[i]);
                    triIndices.push_back(rawIndices[i + 1u]);
                }
            }

            if (flipWinding) {
                for (size_t i = 0u; i + 2u < triIndices.size(); i += 3u) {
                    std::swap(triIndices[i + 1u], triIndices[i + 2u]);
                }
            }

            if (totalVerts + static_cast<uint64_t>(vertCount) > kMaxTotalVertices ||
                totalIndices + static_cast<uint64_t>(triIndices.size()) > kMaxTotalIndices) {
                return Fail(outError, "GLB: baked geometry exceeds vertex or index cap");
            }

            std::vector<InstancedMeshVertex> primVerts(vertCount);
            for (uint32_t i = 0u; i < vertCount; ++i) {
                InstancedMeshVertex& dv = primVerts[i];
                const uint8_t* posPtr = AccessorElementPtr(binChunkData, bufferViews, posAcc, i);
                float localPos[3] = {
                    ReadF32Le(posPtr + 0u),
                    ReadF32Le(posPtr + 4u),
                    ReadF32Le(posPtr + 8u),
                };
                if (!std::isfinite(localPos[0]) || !std::isfinite(localPos[1]) || !std::isfinite(localPos[2])) {
                    return Fail(outError, "GLB: non-finite POSITION value");
                }
                TransformPoint(worldMat, localPos, dv.pos);
                ApplyUpAxis(upAxis, dv.pos);
                if (!std::isfinite(dv.pos[0]) || !std::isfinite(dv.pos[1]) || !std::isfinite(dv.pos[2])) {
                    return Fail(outError, "GLB: transformed vertex position is non-finite");
                }

                if (normAcc) {
                    const uint8_t* nPtr = AccessorElementPtr(binChunkData, bufferViews, *normAcc, i);
                    float localN[3] = {
                        ReadF32Le(nPtr + 0u),
                        ReadF32Le(nPtr + 4u),
                        ReadF32Le(nPtr + 8u),
                    };
                    if (!std::isfinite(localN[0]) || !std::isfinite(localN[1]) || !std::isfinite(localN[2])) {
                        dv.normal[0] = 0.0f;
                        dv.normal[1] = 0.0f;
                        dv.normal[2] = 1.0f;
                    } else {
                        TransformDir3(normalMat, localN, dv.normal);
                        ApplyUpAxis(upAxis, dv.normal);
                        NormalizeOrFallbackUp(dv.normal);
                    }
                } else {
                    dv.normal[0] = 0.0f;
                    dv.normal[1] = 0.0f;
                    dv.normal[2] = 0.0f;
                }

                if (uvAcc) {
                    const uint8_t* uvPtr = AccessorElementPtr(binChunkData, bufferViews, *uvAcc, i);
                    float u = 0.0f, v = 0.0f;
                    if (!ReadNormalizedComponent(uvPtr, uvAcc->componentType, 0u, u) ||
                        !ReadNormalizedComponent(uvPtr, uvAcc->componentType, 1u, v)) {
                        return Fail(outError, "GLB: non-finite TEXCOORD_0 value");
                    }
                    dv.uv[0] = u;
                    dv.uv[1] = v;
                } else {
                    dv.uv[0] = 0.0f;
                    dv.uv[1] = 0.0f;
                }

                if (colAcc) {
                    const uint8_t* cPtr = AccessorElementPtr(binChunkData, bufferViews, *colAcc, i);
                    float c[4] = {1.0f, 1.0f, 1.0f, 1.0f};
                    for (uint32_t ch = 0u; ch < colAcc->numComponents; ++ch) {
                        if (!ReadNormalizedComponent(cPtr, colAcc->componentType, ch, c[ch])) {
                            return Fail(outError, "GLB: non-finite COLOR_0 value");
                        }
                        c[ch] = std::clamp(c[ch], 0.0f, 1.0f);
                    }
                    dv.color[0] = c[0];
                    dv.color[1] = c[1];
                    dv.color[2] = c[2];
                    dv.color[3] = c[3];
                } else {
                    dv.color[0] = 0.0f;
                    dv.color[1] = 0.0f;
                    dv.color[2] = 0.0f;
                    dv.color[3] = 1.0f;
                }
            }

            // Compute smooth area-weighted vertex normals when NORMAL was omitted.
            if (!normAcc) {
                for (size_t i = 0u; i + 2u < triIndices.size(); i += 3u) {
                    const uint32_t i0 = triIndices[i + 0u];
                    const uint32_t i1 = triIndices[i + 1u];
                    const uint32_t i2 = triIndices[i + 2u];
                    const float* p0 = primVerts[i0].pos;
                    const float* p1 = primVerts[i1].pos;
                    const float* p2 = primVerts[i2].pos;

                    const float e1x = p1[0] - p0[0];
                    const float e1y = p1[1] - p0[1];
                    const float e1z = p1[2] - p0[2];
                    const float e2x = p2[0] - p0[0];
                    const float e2y = p2[1] - p0[1];
                    const float e2z = p2[2] - p0[2];

                    const float fnx = e1y * e2z - e1z * e2y;
                    const float fny = e1z * e2x - e1x * e2z;
                    const float fnz = e1x * e2y - e1y * e2x;

                    for (uint32_t idx : {i0, i1, i2}) {
                        primVerts[idx].normal[0] += fnx;
                        primVerts[idx].normal[1] += fny;
                        primVerts[idx].normal[2] += fnz;
                    }
                }
                for (InstancedMeshVertex& dv : primVerts) {
                    NormalizeOrFallbackUp(dv.normal);
                }
            }

            BakedBucket& bucket = buckets[matIdx];
            const uint32_t bucketVertexBase = static_cast<uint32_t>(bucket.vertices.size());
            bucket.vertices.insert(bucket.vertices.end(), primVerts.begin(), primVerts.end());
            bucket.hasColor0.insert(bucket.hasColor0.end(), vertCount, colAcc ? 1u : 0u);
            bucket.indices.reserve(bucket.indices.size() + triIndices.size());
            for (uint32_t idx : triIndices) {
                bucket.indices.push_back(bucketVertexBase + idx);
            }

            totalVerts += static_cast<uint64_t>(vertCount);
            totalIndices += static_cast<uint64_t>(triIndices.size());
        }
        return true;
    };

    size_t visitedNodeCount = 0u;
    auto walkNode = [&](auto& self, uint32_t nodeIdx, const Mat4Col& parentMat, uint32_t depth) -> bool {
        if (depth > kMaxNodeDepth) {
            return Fail(outError, "GLB: node traversal depth limit exceeded");
        }
        if (++visitedNodeCount > nodes.size()) {
            return Fail(outError, "GLB: node traversal exceeded total node count");
        }
        const GltfNode& n = nodes[nodeIdx];
        const Mat4Col worldMat = MulMat4(parentMat, n.localMatrix);
        if (n.meshIndex >= 0) {
            if (!bakeMesh(static_cast<uint32_t>(n.meshIndex), worldMat)) {
                return false;
            }
        }
        for (uint32_t childIdx : n.children) {
            if (!self(self, childIdx, worldMat, depth + 1u)) {
                return false;
            }
        }
        return true;
    };

    const Mat4Col identity = MakeIdentityMat4();
    if (const JsonValue* scenesVal = root.Find("scenes")) {
        if (scenesVal->type != JsonValue::Type::Array || scenesVal->arrVal.empty()) {
            return Fail(outError, "GLB: 'scenes' must be a non-empty array when present");
        }
        uint32_t sceneIdx = 0u;
        if (const JsonValue* defScene = root.Find("scene")) {
            if (!TryGetU32(defScene, sceneIdx) || sceneIdx >= scenesVal->arrVal.size()) {
                return Fail(outError, "GLB: default 'scene' index out of range");
            }
        }
        const JsonValue& sceneObj = scenesVal->arrVal[sceneIdx];
        if (sceneObj.type != JsonValue::Type::Object) {
            return Fail(outError, "GLB: scene entry must be an object");
        }
        if (const JsonValue* sceneNodes = sceneObj.Find("nodes")) {
            if (sceneNodes->type != JsonValue::Type::Array) {
                return Fail(outError, "GLB: scene.nodes must be an array");
            }
            std::vector<uint8_t> seenSceneRoot(nodes.size(), 0u);
            for (const JsonValue& nIdxVal : sceneNodes->arrVal) {
                uint32_t nIdx = 0u;
                if (!TryGetU32(&nIdxVal, nIdx) || nIdx >= nodes.size()) {
                    return Fail(outError, "GLB: scene.nodes index out of range");
                }
                if (seenSceneRoot[nIdx] != 0u) {
                    return Fail(outError, "GLB: duplicate root node index in scene.nodes");
                }
                if (nodeInDegree[nIdx] != 0u) {
                    return Fail(outError, "GLB: scene.nodes entry is not a root node");
                }
                seenSceneRoot[nIdx] = 1u;
                if (!walkNode(walkNode, nIdx, identity, 0u)) {
                    return false;
                }
            }
        }
    } else if (!nodes.empty()) {
        for (size_t i = 0u; i < nodes.size(); ++i) {
            if (nodeInDegree[i] == 0u) {
                if (!walkNode(walkNode, static_cast<uint32_t>(i), identity, 0u)) {
                    return false;
                }
            }
        }
    } else {
        if (!bakeMesh(0u, identity)) {
            return false;
        }
    }

    if (totalVerts == 0u || totalIndices == 0u) {
        return Fail(outError, "GLB: no triangle geometry found in scene");
    }

    // -----------------------------------------------------------------------
    // 8. Compute global AABB, fill fallback COLOR_0, and build unified buffers
    // -----------------------------------------------------------------------
    float minP[3] = {
        std::numeric_limits<float>::infinity(),
        std::numeric_limits<float>::infinity(),
        std::numeric_limits<float>::infinity(),
    };
    float maxP[3] = {
        -std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
        -std::numeric_limits<float>::infinity(),
    };

    for (const BakedBucket& b : buckets) {
        for (const InstancedMeshVertex& v : b.vertices) {
            for (int k = 0; k < 3; ++k) {
                minP[k] = std::min(minP[k], v.pos[k]);
                maxP[k] = std::max(maxP[k], v.pos[k]);
            }
        }
    }

    for (int k = 0; k < 3; ++k) {
        outMesh.minPos[k] = minP[k];
        outMesh.maxPos[k] = maxP[k];
    }
    outMesh.height = std::max(0.0f, maxP[2] - minP[2]);
    const float invHeight = 1.0f / std::max(outMesh.height, 1.0e-3f);

    outMesh.vertices.reserve(static_cast<size_t>(totalVerts));
    outMesh.indices.reserve(static_cast<size_t>(totalIndices));

    for (uint32_t m = 0u; m < kGlbMaxMaterials; ++m) {
        BakedBucket& b = buckets[m];
        if (b.vertices.empty() || b.indices.empty()) {
            continue;
        }

        for (size_t i = 0u; i < b.vertices.size(); ++i) {
            if (b.hasColor0[i] == 0u) {
                InstancedMeshVertex& v = b.vertices[i];
                const float normH = std::clamp((v.pos[2] - minP[2]) * invHeight, 0.0f, 1.0f);
                const float swayWeight = std::pow(normH, 1.8f);
                v.color[0] = swayWeight;
                v.color[1] = SpatialHash01(v.pos[0], v.pos[1], v.pos[2]);
                v.color[2] = swayWeight;
                v.color[3] = 1.0f;
            }
        }

        GlbSubmesh sub{};
        sub.materialIndex = m;
        sub.baseVertex = static_cast<uint32_t>(outMesh.vertices.size());
        sub.vertexCount = static_cast<uint32_t>(b.vertices.size());
        sub.indexOffset = static_cast<uint32_t>(outMesh.indices.size());
        sub.indexCount = static_cast<uint32_t>(b.indices.size());

        outMesh.vertices.insert(outMesh.vertices.end(), b.vertices.begin(), b.vertices.end());
        outMesh.indices.insert(outMesh.indices.end(), b.indices.begin(), b.indices.end());
        outMesh.submeshes.push_back(sub);
    }

    return !outMesh.submeshes.empty();
}

bool LoadGlbFromFile(
    const std::wstring& path,
    GlbUpAxis upAxis,
    GlbMeshData& outMesh,
    std::string* outError
) {
    outMesh = {};
    if (outError) {
        outError->clear();
    }
    if (path.empty()) {
        return Fail(outError, "GLB: empty file path");
    }

    HANDLE hFile = CreateFileW(
        path.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL | FILE_FLAG_SEQUENTIAL_SCAN,
        nullptr
    );
    if (hFile == INVALID_HANDLE_VALUE) {
        return Fail(outError, "GLB: failed to open file");
    }

    LARGE_INTEGER fileSize{};
    if (!GetFileSizeEx(hFile, &fileSize) || fileSize.QuadPart <= 0) {
        CloseHandle(hFile);
        return Fail(outError, "GLB: failed to query file size or file is empty");
    }
    if (static_cast<uint64_t>(fileSize.QuadPart) > kGlbMaxFileBytes) {
        CloseHandle(hFile);
        return Fail(outError, "GLB: file exceeds 32 MB size cap");
    }

    const size_t totalBytes = static_cast<size_t>(fileSize.QuadPart);
    std::vector<uint8_t> buffer(totalBytes);
    size_t totalRead = 0u;
    while (totalRead < totalBytes) {
        const size_t remaining = totalBytes - totalRead;
        const DWORD chunk = static_cast<DWORD>(std::min<size_t>(remaining, 4u * 1024u * 1024u));
        DWORD bytesRead = 0u;
        if (!ReadFile(hFile, buffer.data() + totalRead, chunk, &bytesRead, nullptr) || bytesRead == 0u) {
            CloseHandle(hFile);
            return Fail(outError, "GLB: failed to read file contents");
        }
        totalRead += static_cast<size_t>(bytesRead);
    }
    CloseHandle(hFile);

    return LoadGlbFromMemory(buffer.data(), buffer.size(), upAxis, outMesh, outError);
}

} // namespace bw::dx7
