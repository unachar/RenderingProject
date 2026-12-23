#pragma once
// Geometry Nodes の基本型。Windows / D3D12 に依存しない（ツール・テスト・エンジンで同じコードを使う）。
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <memory>
#include <string>
#include <variant>
#include <vector>

namespace GeoNodes
{
    inline constexpr float kPi = 3.14159265358979f;

    struct Float2
    {
        float x = 0, y = 0;
    };

    struct Float3
    {
        float x = 0, y = 0, z = 0;

        Float3() = default;
        constexpr Float3(float a, float b, float c) : x(a), y(b), z(c) {}
        constexpr explicit Float3(float v) : x(v), y(v), z(v) {}

        Float3 operator+(const Float3& o) const { return {x + o.x, y + o.y, z + o.z}; }
        Float3 operator-(const Float3& o) const { return {x - o.x, y - o.y, z - o.z}; }
        Float3 operator*(const Float3& o) const { return {x * o.x, y * o.y, z * o.z}; }
        Float3 operator*(float s) const { return {x * s, y * s, z * s}; }
        Float3 operator/(float s) const { return {x / s, y / s, z / s}; }
        Float3 operator-() const { return {-x, -y, -z}; }
        Float3& operator+=(const Float3& o) { x += o.x; y += o.y; z += o.z; return *this; }
        bool operator==(const Float3& o) const { return x == o.x && y == o.y && z == o.z; }
        float& operator[](int i) { return i == 0 ? x : (i == 1 ? y : z); }
        float operator[](int i) const { return i == 0 ? x : (i == 1 ? y : z); }
    };

    struct Float4
    {
        float x = 0, y = 0, z = 0, w = 0;

        Float4() = default;
        constexpr Float4(float a, float b, float c, float d) : x(a), y(b), z(c), w(d) {}
        Float4 operator+(const Float4& o) const { return {x + o.x, y + o.y, z + o.z, w + o.w}; }
        Float4 operator*(float s) const { return {x * s, y * s, z * s, w * s}; }
        bool operator==(const Float4& o) const { return x == o.x && y == o.y && z == o.z && w == o.w; }
    };

    inline float Dot(const Float3& a, const Float3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
    inline Float3 Cross(const Float3& a, const Float3& b)
    {
        return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
    }
    inline float Length(const Float3& a) { return std::sqrt(Dot(a, a)); }
    inline Float3 Normalize(const Float3& a, const Float3& fallback = {0, 1, 0})
    {
        const float l = Length(a);
        return l > 1e-20f && std::isfinite(l) ? a / l : fallback;
    }
    inline Float3 Min(const Float3& a, const Float3& b)
    {
        return {(std::min)(a.x, b.x), (std::min)(a.y, b.y), (std::min)(a.z, b.z)};
    }
    inline Float3 Max(const Float3& a, const Float3& b)
    {
        return {(std::max)(a.x, b.x), (std::max)(a.y, b.y), (std::max)(a.z, b.z)};
    }
    inline float Lerp(float a, float b, float t) { return a + (b - a) * t; }
    inline Float3 Lerp(const Float3& a, const Float3& b, float t) { return a + (b - a) * t; }
    inline bool IsFinite(const Float3& a) { return std::isfinite(a.x) && std::isfinite(a.y) && std::isfinite(a.z); }

    // 行ベクトル規約（v' = v * M）。エンジンの DirectXMath と同じ並び
    struct Matrix
    {
        float m[4][4]{{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};

        Float3 Point(const Float3& p) const
        {
            return {p.x * m[0][0] + p.y * m[1][0] + p.z * m[2][0] + m[3][0],
                    p.x * m[0][1] + p.y * m[1][1] + p.z * m[2][1] + m[3][1],
                    p.x * m[0][2] + p.y * m[1][2] + p.z * m[2][2] + m[3][2]};
        }
        Float3 Vector(const Float3& p) const
        {
            return {p.x * m[0][0] + p.y * m[1][0] + p.z * m[2][0], p.x * m[0][1] + p.y * m[1][1] + p.z * m[2][1],
                    p.x * m[0][2] + p.y * m[1][2] + p.z * m[2][2]};
        }
        // 法線は余因子行列で変換する（非一様スケールと鏡映でも正しい向き）
        Float3 Normal(const Float3& n) const
        {
            const Float3 a{m[0][0], m[0][1], m[0][2]}, b{m[1][0], m[1][1], m[1][2]}, c{m[2][0], m[2][1], m[2][2]};
            const Float3 r = Cross(b, c) * n.x + Cross(c, a) * n.y + Cross(a, b) * n.z;
            return Normalize(Determinant() < 0 ? -r : r, n);
        }
        float Determinant() const
        {
            const Float3 a{m[0][0], m[0][1], m[0][2]}, b{m[1][0], m[1][1], m[1][2]}, c{m[2][0], m[2][1], m[2][2]};
            return Dot(a, Cross(b, c));
        }
        Matrix operator*(const Matrix& o) const
        {
            Matrix r;
            for (int i = 0; i < 4; ++i)
                for (int j = 0; j < 4; ++j)
                {
                    float s = 0;
                    for (int k = 0; k < 4; ++k)
                        s += m[i][k] * o.m[k][j];
                    r.m[i][j] = s;
                }
            return r;
        }
        Float3 Translation() const { return {m[3][0], m[3][1], m[3][2]}; }

        static Matrix Translate(const Float3& t)
        {
            Matrix r;
            r.m[3][0] = t.x, r.m[3][1] = t.y, r.m[3][2] = t.z;
            return r;
        }
        static Matrix Scale(const Float3& s)
        {
            Matrix r;
            r.m[0][0] = s.x, r.m[1][1] = s.y, r.m[2][2] = s.z;
            return r;
        }
        // XYZ オイラー角（ラジアン）。X → Y → Z の順に回す
        static Matrix Rotate(const Float3& e)
        {
            const float cx = std::cos(e.x), sx = std::sin(e.x), cy = std::cos(e.y), sy = std::sin(e.y),
                        cz = std::cos(e.z), sz = std::sin(e.z);
            Matrix r;
            r.m[0][0] = cy * cz, r.m[0][1] = cy * sz, r.m[0][2] = -sy;
            r.m[1][0] = sx * sy * cz - cx * sz, r.m[1][1] = sx * sy * sz + cx * cz, r.m[1][2] = sx * cy;
            r.m[2][0] = cx * sy * cz + sx * sz, r.m[2][1] = cx * sy * sz - sx * cz, r.m[2][2] = cx * cy;
            return r;
        }
        static Matrix Compose(const Float3& t, const Float3& r, const Float3& s)
        {
            return Scale(s) * Rotate(r) * Translate(t);
        }
        // 逆行列（アフィン前提）。特異なら false
        bool InverseAffine(Matrix& out) const
        {
            const float d = Determinant();
            if (!(std::fabs(d) > 1e-30f) || !std::isfinite(d))
                return false;
            const Float3 a{m[0][0], m[0][1], m[0][2]}, b{m[1][0], m[1][1], m[1][2]}, c{m[2][0], m[2][1], m[2][2]};
            const Float3 x = Cross(b, c) / d, y = Cross(c, a) / d, z = Cross(a, b) / d;
            out = {};
            out.m[0][0] = x.x, out.m[1][0] = x.y, out.m[2][0] = x.z;
            out.m[0][1] = y.x, out.m[1][1] = y.y, out.m[2][1] = y.z;
            out.m[0][2] = z.x, out.m[1][2] = z.y, out.m[2][2] = z.z;
            const Float3 t = out.Vector(Translation());
            out.m[3][0] = -t.x, out.m[3][1] = -t.y, out.m[3][2] = -t.z;
            return true;
        }
    };

    // 回転行列（スケールなし）から Rotate() の逆を求める
    inline Float3 EulerFromMatrix(const Matrix& r)
    {
        const float sy = std::clamp(-r.m[0][2], -1.0f, 1.0f);
        const float y = std::asin(sy);
        if (std::fabs(sy) < 0.99999f)
            return {std::atan2(r.m[1][2], r.m[2][2]), y, std::atan2(r.m[0][1], r.m[0][0])};
        return {std::atan2(-r.m[2][1], r.m[1][1]), y, 0};
    }

    // Y 軸を direction に合わせる回転（オイラー角）
    inline Float3 AlignYToVector(const Float3& direction)
    {
        const Float3 y = Normalize(direction);
        const Float3 helper = std::fabs(y.x) < 0.9f ? Float3{1, 0, 0} : Float3{0, 0, 1};
        const Float3 z = Normalize(Cross(helper, y), {0, 0, 1});
        const Float3 x = Cross(y, z);
        Matrix r;
        r.m[0][0] = x.x, r.m[0][1] = x.y, r.m[0][2] = x.z;
        r.m[1][0] = y.x, r.m[1][1] = y.y, r.m[1][2] = y.z;
        r.m[2][0] = z.x, r.m[2][1] = z.y, r.m[2][2] = z.z;
        return EulerFromMatrix(r);
    }

    struct Bounds
    {
        Float3 Lo{(std::numeric_limits<float>::max)()}, Hi{-(std::numeric_limits<float>::max)()};

        void Add(const Float3& p) { Lo = Min(Lo, p), Hi = Max(Hi, p); }
        void Add(const Bounds& b)
        {
            if (b.Valid())
                Add(b.Lo), Add(b.Hi);
        }
        bool Valid() const { return Lo.x <= Hi.x && Lo.y <= Hi.y && Lo.z <= Hi.z; }
        Float3 Center() const { return (Lo + Hi) * 0.5f; }
        Float3 Size() const { return Hi - Lo; }
        Bounds Expanded(float r) const
        {
            Bounds b = *this;
            b.Lo = b.Lo - Float3(r), b.Hi = b.Hi + Float3(r);
            return b;
        }
        Bounds Transformed(const Matrix& m) const
        {
            Bounds b;
            if (Valid())
                for (int i = 0; i < 8; ++i)
                    b.Add(m.Point({i & 1 ? Hi.x : Lo.x, i & 2 ? Hi.y : Lo.y, i & 4 ? Hi.z : Lo.z}));
            return b;
        }
    };

    // ソケットの型。Geometry 系（Mesh / Points / Curve / Instances / Volume / Sdf）はどれも GeometrySet を運ぶ
    enum class SocketType : uint8_t
    {
        Geometry, Mesh, Points, Curve, Instances, Sdf, Volume,
        Float, Int, Bool, Vector, Color, String, Material, Object, Collection,
        Any, // Reroute / Group の未確定ソケット
        Count
    };

    inline bool IsGeometry(SocketType t) { return t <= SocketType::Volume; }
    inline bool IsNumeric(SocketType t) { return t >= SocketType::Float && t <= SocketType::Color; }

    inline const char* TypeName(SocketType t)
    {
        static const char* const names[] = {"Geometry", "Mesh", "Points", "Curve", "Instances", "SDF",
                                            "Volume", "Float", "Integer", "Boolean", "Vector", "Color",
                                            "String", "Material", "Object", "Collection", "Any"};
        return t < SocketType::Count ? names[static_cast<int>(t)] : "?";
    }

    enum class Domain : uint8_t
    {
        Point, Edge, Face, Corner, Spline, Instance, Voxel, Count
    };

    inline const char* DomainName(Domain d)
    {
        static const char* const names[] = {"Point", "Edge", "Face", "Face Corner", "Spline", "Instance", "Voxel"};
        return d < Domain::Count ? names[static_cast<int>(d)] : "?";
    }

    // 属性配列。Bool は uint8_t で持つ（vector<bool> は並列書き込みできない）
    using GArray = std::variant<std::vector<float>, std::vector<int32_t>, std::vector<uint8_t>, std::vector<Float3>,
                                std::vector<Float4>>;

    inline size_t ArraySize(const GArray& a) { return std::visit([](const auto& v) { return v.size(); }, a); }
    inline size_t ArrayBytes(const GArray& a)
    {
        return std::visit([](const auto& v) { return v.capacity() * sizeof(v[0]); }, a);
    }
    inline SocketType ArrayType(const GArray& a)
    {
        static constexpr SocketType types[] = {SocketType::Float, SocketType::Int, SocketType::Bool,
                                               SocketType::Vector, SocketType::Color};
        return types[a.index()];
    }
    inline GArray MakeArray(SocketType t, size_t n)
    {
        switch (t)
        {
            case SocketType::Int: return std::vector<int32_t>(n);
            case SocketType::Bool: return std::vector<uint8_t>(n);
            case SocketType::Vector: return std::vector<Float3>(n);
            case SocketType::Color: return std::vector<Float4>(n);
            default: return std::vector<float>(n);
        }
    }

    // ---- 型変換規則（Blender と同じ考え方。変換表は Docs/geometry-nodes/architecture.md）
    //  Float→Int は切り捨てでなく四捨五入、>0 が true、Vector→Float は平均、Color→Float は輝度
    inline int32_t ToInt(float v)
    {
        return std::isfinite(v) ? static_cast<int32_t>(std::clamp(std::floor(v + 0.5f), -2.1e9f, 2.1e9f)) : 0;
    }
    template <typename To, typename From> To Convert(const From& v)
    {
        if constexpr (std::is_same_v<To, From>)
            return v;
        else if constexpr (std::is_same_v<From, Float3>)
        {
            if constexpr (std::is_same_v<To, Float4>)
                return Float4{v.x, v.y, v.z, 1};
            else if constexpr (std::is_same_v<To, uint8_t>)
                return static_cast<uint8_t>(v.x != 0 || v.y != 0 || v.z != 0);
            else
                return Convert<To>((v.x + v.y + v.z) / 3.0f);
        }
        else if constexpr (std::is_same_v<From, Float4>)
        {
            if constexpr (std::is_same_v<To, Float3>)
                return Float3{v.x, v.y, v.z};
            else
                return Convert<To>(v.x * 0.2126f + v.y * 0.7152f + v.z * 0.0722f);
        }
        else if constexpr (std::is_same_v<To, Float3>)
            return Float3(static_cast<float>(v));
        else if constexpr (std::is_same_v<To, Float4>)
            return Float4{static_cast<float>(v), static_cast<float>(v), static_cast<float>(v), 1};
        else if constexpr (std::is_same_v<To, uint8_t>)
            return static_cast<uint8_t>(v > 0);
        else if constexpr (std::is_same_v<To, int32_t> && std::is_same_v<From, float>)
            return ToInt(v);
        else
            return static_cast<To>(v);
    }

    inline GArray ConvertArray(const GArray& a, SocketType to)
    {
        if (ArrayType(a) == to)
            return a;
        GArray out = MakeArray(to, ArraySize(a));
        std::visit(
            [](const auto& src, auto& dst) {
                using To = std::decay_t<decltype(dst[0])>;
                for (size_t i = 0; i < src.size(); ++i)
                    dst[i] = Convert<To>(src[i]);
            },
            a, out);
        return out;
    }

    template <typename T> std::vector<T> ConvertTo(GArray&& a)
    {
        if (auto* direct = std::get_if<std::vector<T>>(&a))
            return std::move(*direct);
        std::vector<T> out(ArraySize(a));
        std::visit([&](const auto& src) {
            for (size_t i = 0; i < src.size(); ++i)
                out[i] = Convert<T>(src[i]);
        }, a);
        return out;
    }

    // ---- ハッシュ（評価キャッシュのキーと決定的な乱数）
    inline uint32_t HashU32(uint32_t v)
    {
        v ^= v >> 16;
        v *= 0x7feb352du;
        v ^= v >> 15;
        v *= 0x846ca68bu;
        return v ^ (v >> 16);
    }
    inline uint32_t HashU32(uint32_t a, uint32_t b) { return HashU32(a * 0x9e3779b9u ^ (b + 0x85ebca6bu)); }
    inline uint32_t HashU32(uint32_t a, uint32_t b, uint32_t c) { return HashU32(HashU32(a, b), c); }
    inline float Unit(uint32_t h) { return static_cast<float>(h >> 8) * (1.0f / 16777216.0f); }

    struct Hasher
    {
        uint64_t Value = 0xcbf29ce484222325ull;

        void Bytes(const void* data, size_t size)
        {
            const auto* p = static_cast<const unsigned char*>(data);
            for (; size >= 8; size -= 8, p += 8)
            {
                uint64_t v;
                std::memcpy(&v, p, 8);
                Value = (Value ^ v) * 0x9e3779b97f4a7c15ull;
                Value ^= Value >> 32;
            }
            for (; size; --size)
                Value = (Value ^ *p++) * 0x100000001b3ull;
        }
        Hasher& Add(uint64_t v) { Bytes(&v, 8); return *this; }
        Hasher& Add(float v) { v = v == 0 ? 0 : v; Bytes(&v, 4); return *this; }
        Hasher& Add(const std::string& s) { Add(static_cast<uint64_t>(s.size())); Bytes(s.data(), s.size()); return *this; }
    };

    // ---- 書き込み時コピーの配列。GeometrySet の複製を安価にする
    template <typename T> class CowArray
    {
      public:
        const std::vector<T>& Get() const { return m_Data ? *m_Data : Empty(); }
        size_t Size() const { return m_Data ? m_Data->size() : 0; }
        const T& operator[](size_t i) const { return (*m_Data)[i]; }
        std::vector<T>& Write()
        {
            if (!m_Data)
                m_Data = std::make_shared<std::vector<T>>();
            else if (m_Data.use_count() > 1)
                m_Data = std::make_shared<std::vector<T>>(*m_Data);
            return *m_Data;
        }
        void Set(std::vector<T>&& v) { m_Data = std::make_shared<std::vector<T>>(std::move(v)); }
        bool SharesWith(const CowArray& o) const { return m_Data && m_Data == o.m_Data; }
        size_t Bytes() const { return m_Data ? m_Data->capacity() * sizeof(T) : 0; }

      private:
        static const std::vector<T>& Empty()
        {
            static const std::vector<T> empty;
            return empty;
        }
        std::shared_ptr<std::vector<T>> m_Data;
    };
}
