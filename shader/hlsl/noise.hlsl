#ifndef RENDER_NOISE_HLSL
#define RENDER_NOISE_HLSL

// オクターブ / ドメインワープのループの属性。マテリアルの専用シェーダー（値も定数の版）は空にして、
// 回数が定数になったループをコンパイラーが展開できるようにする（周波数・振幅・シードが定数に畳まれる）
#ifndef MG_NOISE_OCTAVE_LOOP
#define MG_NOISE_OCTAVE_LOOP [loop]
#endif

// Slang の自動微分で勾配版を生成するとき（shader/slang/ProceduralTextureGradient.slang）だけ意味を持つ。
// NOISE_DIFFERENTIABLE: 微分する関数の印。DXC でコンパイルするときは空。
// NOISE_BAND_LIMIT_DERIVATIVE: 値はそのままで、導関数だけを帯域制限する。cycles は半ステップあたりの周期数。
//   中心差分 (f(x+e) - f(x-e)) / 2e は周波数 k の成分を sinc(2πke) 倍にするので、勾配版も同じ減衰を掛けて揃える。
#ifndef NOISE_DIFFERENTIABLE
#define NOISE_DIFFERENTIABLE
#endif
#ifndef NOISE_LATTICE_DIFFERENTIABLE
#define NOISE_LATTICE_DIFFERENTIABLE NOISE_DIFFERENTIABLE
#endif
// NOISE_NO_DIFF: 微分しない float 引数の印（Slang の no_diff）。DXC では空。
#ifndef NOISE_NO_DIFF
#define NOISE_NO_DIFF
#endif
// NOISE_NO_DIFF_VALUE: 導関数が 0 の式（floor など）の印（Slang の no_diff(式)）。DXC では式そのもの。
#ifndef NOISE_NO_DIFF_VALUE
#define NOISE_NO_DIFF_VALUE(expression) (expression)
#endif
// NOISE_DIFF_MAX_ITERS: 回数が実行時に決まるループの上限（Slang の [MaxIters(n)]）。DXC では空。
#ifndef NOISE_DIFF_MAX_ITERS
#define NOISE_DIFF_MAX_ITERS(count)
#endif
// NOISE_DIFF_UNROLL: [unroll] のループを Slang 側でも展開させる（[ForceUnroll]）。生成された HLSL では
//   ループ属性が落ちるため、展開しないと局所配列（格子の角など）が動的インデックスのままスクラッチに置かれる。DXC では空。
#ifndef NOISE_DIFF_UNROLL
#define NOISE_DIFF_UNROLL
#endif
// NOISE_SMOOTH_DIFFERENTIABLE: Smooth（smoothstep）の印。勾配版では、画素幅の割線を返す専用の導関数を付ける。DXC では空。
#ifndef NOISE_SMOOTH_DIFFERENTIABLE
#define NOISE_SMOOTH_DIFFERENTIABLE
#endif
// NOISE_CREASE_MIN / NOISE_CREASE_MAX: a <= b が分かっている 2 値の小さい方 / 大きい方。値は a / b そのもの。
//   勾配版では、Worley の F1 と F2 が入れ替わる折れ目で、導関数を画素幅の割線にする（min / max の滑らかな導関数）。
#ifndef NOISE_CREASE_MIN
#define NOISE_CREASE_MIN(a, b) (a)
#define NOISE_CREASE_MAX(a, b) (b)
#endif
// NOISE_SATURATE_RANGE: saturate(x)。mayClip = false は「x は作りから [0, 1] に収まり、丸めの保険でしかない」の印。
//   勾配版では、そのときだけ割線ではなく普通の微分にする（割線は線形外挿で、はみ出さない値もはみ出すと見なすため）。
#ifndef NOISE_SATURATE_RANGE
#define NOISE_SATURATE_RANGE(x, mayClip) saturate(x)
#endif
#ifndef NOISE_BAND_LIMIT_DERIVATIVE
#define NOISE_BAND_LIMIT_DERIVATIVE(value, cycles) (value)
#endif

// Include-only noise library. No shader entry point or resource bindings.
// File-global, compile-time constants shared by all noise hash implementations.
// Preserve these exact values: changing them changes generated noise patterns.
namespace NoiseHashConstants
{
    static const uint MixMultiplierA = 0x7feb352du;
    static const uint MixMultiplierB = 0x846ca68bu;
    static const uint CoordinateMultiplierX = 0x8da6b343u;
    static const uint CoordinateMultiplierY = 0xd8163841u;
    static const uint CoordinateMultiplierZ = 0xcb1ab31fu;
    static const uint FeatureSeedY = 0x68bc21ebu;
    static const uint FeatureSeedZ = 0x02e5be93u;
    static const uint CellValueSeed = 0xb5297a4du;
    static const uint SequenceMultiplier = 0x9e3779b9u;
    static const uint FeatureRadiusSeed = 0x1b56c4e9u;
    static const uint FeaturePhaseSeed = 0x967a889bu;
    static const uint DeformationMultiplierY = 0x85ebca6bu;
    static const uint CloudMultiplierX = 1597334677u;
    static const uint CloudMultiplierY = 3812015801u;
    static const uint CloudMultiplierZ = 2798796415u;
    static const uint SpectralWaveStride = 1013u;
    static const uint SpectralPhaseStride = 7919u;
    static const uint VectorOffsetY = 17u;
    static const uint VectorOffsetZ = 31u;
    static const uint MixShiftFirst = 16u;
    static const uint MixShiftSecond = 15u;
    static const uint FractionShift = 8u;
    static const float HashToUnitScale = 16777216.0;
    static const float HashToUnit32Scale = 4294967296.0;
    static const float HashFloatMultiplier = 0.1031f;
    static const float HashFloatOffset = 33.33f;
    static const float ContactShadowMultiplier = 52.9829189f;
    static const float ContactShadowDotX = 0.06711056f;
    static const float ContactShadowDotY = 0.00583715f;
}


namespace TextureNoise
{
    static const uint BasisPerlin = 0;
    static const uint BasisValue = 1;
    static const uint BasisWorley = 2;
    static const uint BasisCellEdge = 3;
    static const uint BasisWhite = 4;
    static const uint BasisSimplex = 5;
    static const uint BasisVoronoi = 6;
    static const uint BasisCell = 7;
    static const uint BasisGabor = 8;
    static const uint BasisWavelet = 9;
    static const uint BasisCurl = 10;
    static const uint BasisValueGradient = 11;
    static const uint BasisSparseConvolution = 12;
    static const uint BasisSpot = 13;
    static const uint BasisLocalRandom = 14;
    static const uint BasisChevron = 15;
    static const uint BasisLatticeFree = 16;
    static const uint BasisPhasor = 17;
    static const uint BasisAnisotropicGabor = 18;
    static const uint BasisHarmonic = 19;
    static const uint BasisFlow = 20;
    static const uint BasisRidged = 21;
    static const uint FractalFBm = 0, FractalRidged = 1, FractalBillow = 2;
    static const uint FractalTurbulence = 3, FractalHybrid = 4, FractalDomainWarp = 5;
    static const uint FractalNone = 6, FractalMultifractal = 7, FractalHeterogeneous = 8;

    struct NoiseSettings
    {
        float Frequency;
        int Octaves;
        float Lacunarity;
        float Gain;
        float WarpStrength;
        float RidgeOffset;
        uint Tileable;
        float Direction, Anisotropy, KernelFrequency, Phase;
    };

    uint Hash(uint value)
    {
        value ^= value >> NoiseHashConstants::MixShiftFirst;
        value *= NoiseHashConstants::MixMultiplierA;
        value ^= value >> NoiseHashConstants::MixShiftSecond;
        value *= NoiseHashConstants::MixMultiplierB;
        return value ^ (value >> NoiseHashConstants::MixShiftFirst);
    }

    uint Hash3(int3 cell, uint seed)
    {
        return Hash((uint) cell.x * NoiseHashConstants::CoordinateMultiplierX ^
                    Hash((uint) cell.y * NoiseHashConstants::CoordinateMultiplierY ^ Hash((uint) cell.z * NoiseHashConstants::CoordinateMultiplierZ ^ seed)));
    }

    float Unit(uint h)
    {
        return (h >> NoiseHashConstants::FractionShift) / NoiseHashConstants::HashToUnitScale;
    }

    int Wrap(int value, int period)
    {
        if (period <= 0)
        {
            return value;
        }
        if ((uint) value < (uint) period)
        {
            return value;
        }
        int remainder = value % period;
        return remainder < 0 ? remainder + period : remainder;
    }

    int3 WrapCell(int3 cell, int period)
    {
        return int3(Wrap(cell.x, period), Wrap(cell.y, period), Wrap(cell.z, period));
    }

    NOISE_SMOOTH_DIFFERENTIABLE
    float Smooth(float a, float b, float value)
    {
        float t = saturate((value - a) / max(b - a, 1e-6));
        return t * t * (3 - 2 * t);
    }

    NOISE_LATTICE_DIFFERENTIABLE
    float GradientDot(uint h, float3 p)
    {
        switch (h % 12)
        {
            case 0:
                return p.x + p.y;
            case 1:
                return -p.x + p.y;
            case 2:
                return p.x - p.y;
            case 3:
                return -p.x - p.y;
            case 4:
                return p.x + p.z;
            case 5:
                return -p.x + p.z;
            case 6:
                return p.x - p.z;
            case 7:
                return -p.x - p.z;
            case 8:
                return p.y + p.z;
            case 9:
                return -p.y + p.z;
            case 10:
                return p.y - p.z;
            default:
                return -p.y - p.z;
        }
    }

    NOISE_LATTICE_DIFFERENTIABLE
    float3 GradientVector(uint h)
    {
        switch (h % 12u)
        {
            case 0u:
                return float3(1.0f, 1.0f, 0.0f);
            case 1u:
                return float3(-1.0f, 1.0f, 0.0f);
            case 2u:
                return float3(1.0f, -1.0f, 0.0f);
            case 3u:
                return float3(-1.0f, -1.0f, 0.0f);
            case 4u:
                return float3(1.0f, 0.0f, 1.0f);
            case 5u:
                return float3(-1.0f, 0.0f, 1.0f);
            case 6u:
                return float3(1.0f, 0.0f, -1.0f);
            case 7u:
                return float3(-1.0f, 0.0f, -1.0f);
            case 8u:
                return float3(0.0f, 1.0f, 1.0f);
            case 9u:
                return float3(0.0f, -1.0f, 1.0f);
            case 10u:
                return float3(0.0f, 1.0f, -1.0f);
            default:
                return float3(0.0f, -1.0f, -1.0f);
        }
    }

    NOISE_DIFFERENTIABLE
    float2 Worley(float3 p, uint seed, int period)
    {
        const int3 cell = (int3) floor(p);
        const float3 local = p - cell;
        // X 軸のラップと乗算をループ外で 1 回だけ計算し、Z/Y の中間ハッシュも外側ループへ括り出す。
        const uint mx[3] = {
            (uint) Wrap(cell.x - 1, period) * NoiseHashConstants::CoordinateMultiplierX,
            (uint) Wrap(cell.x, period) * NoiseHashConstants::CoordinateMultiplierX,
            (uint) Wrap(cell.x + 1, period) * NoiseHashConstants::CoordinateMultiplierX
        };
        const uint my[3] = {
            (uint) Wrap(cell.y - 1, period) * NoiseHashConstants::CoordinateMultiplierY,
            (uint) Wrap(cell.y, period) * NoiseHashConstants::CoordinateMultiplierY,
            (uint) Wrap(cell.y + 1, period) * NoiseHashConstants::CoordinateMultiplierY
        };
        float2 distances = 1e9;
        [loop]
        for (int z = -1; z <= 1; ++z)
        {
            const uint hz = Hash((uint) Wrap(cell.z + z, period) * NoiseHashConstants::CoordinateMultiplierZ ^ seed);
            [loop]
            for (int y = -1; y <= 1; ++y)
            {
                const uint hyz = Hash(my[y + 1] ^ hz);
                [loop]
                for (int x = -1; x <= 1; ++x)
                {
                    const int3 offset = int3(x, y, z);
                    const uint h = Hash(mx[x + 1] ^ hyz);
                    const float3 jitter = float3(Unit(h), Unit(Hash(h ^ NoiseHashConstants::FeatureSeedY)),
                                                 Unit(Hash(h ^ NoiseHashConstants::FeatureSeedZ)));
                    const float3 delta = (offset - local) + jitter;
                    const float distance = dot(delta, delta);
                    if (distance < distances.x)
                    {
                        distances.y = distances.x;
                        distances.x = distance;
                    }
                    else if (distance < distances.y)
                    {
                        distances.y = distance;
                    }
                }
            }
        }
        distances = float2(NOISE_CREASE_MIN(distances.x, distances.y), NOISE_CREASE_MAX(distances.x, distances.y));
        return sqrt(distances);
    }

    NOISE_LATTICE_DIFFERENTIABLE
    float LatticeCorner(uint basis, uint hash, float3 offset)
    {
        return basis == BasisValue ? Unit(hash) * 2 - 1 : GradientDot(hash, offset);
    }

    NOISE_LATTICE_DIFFERENTIABLE
    float3 LatticeFade(float3 local)
    {
        return local * local * local * (local * (local * 6 - 15) + 10);
    }

    NOISE_LATTICE_DIFFERENTIABLE
    float LatticeBilinear(float4 corners, float2 fade)
    {
        return lerp(lerp(corners.x, corners.y, fade.x), lerp(corners.z, corners.w, fade.x), fade.y);
    }

    NOISE_DIFFERENTIABLE
    float InterpolateLatticeNoise(uint basis, float3 p, uint seed, int period)
    {
        const int3 cell = (int3) floor(p);
        const float3 local = p - cell;
        const float3 fade = LatticeFade(local);

        const int x0 = Wrap(cell.x, period);
        const int y0 = Wrap(cell.y, period);
        const int z0 = Wrap(cell.z, period);
        int x1 = x0 + 1;
        int y1 = y0 + 1;
        int z1 = z0 + 1;
        if (period > 0)
        {
            if (x1 >= period)
            {
                x1 = 0;
            }
            if (y1 >= period)
            {
                y1 = 0;
            }
            if (z1 >= period)
            {
                z1 = 0;
            }
        }

        const uint mx0 = (uint) x0 * NoiseHashConstants::CoordinateMultiplierX;
        const uint mx1 = (uint) x1 * NoiseHashConstants::CoordinateMultiplierX;
        const uint my0 = (uint) y0 * NoiseHashConstants::CoordinateMultiplierY;
        const uint my1 = (uint) y1 * NoiseHashConstants::CoordinateMultiplierY;

        const uint hz0 = Hash((uint) z0 * NoiseHashConstants::CoordinateMultiplierZ ^ seed);
        const uint hy00 = Hash(my0 ^ hz0);
        const uint hy10 = Hash(my1 ^ hz0);

        const float c000 = LatticeCorner(basis, Hash(mx0 ^ hy00), local);
        const float c100 = LatticeCorner(basis, Hash(mx1 ^ hy00), local - float3(1.0f, 0.0f, 0.0f));
        const float c010 = LatticeCorner(basis, Hash(mx0 ^ hy10), local - float3(0.0f, 1.0f, 0.0f));
        const float c110 = LatticeCorner(basis, Hash(mx1 ^ hy10), local - float3(1.0f, 1.0f, 0.0f));
        const float a = LatticeBilinear(float4(c000, c100, c010, c110), fade.xy);

        // UV 平面ノイズ（p.z == 0）など z が格子点上のときは z+1 面の寄与が 0 のため評価を省く。
        if (fade.z == 0.0f)
        {
            return a;
        }

        const uint hz1 = Hash((uint) z1 * NoiseHashConstants::CoordinateMultiplierZ ^ seed);
        const uint hy01 = Hash(my0 ^ hz1);
        const uint hy11 = Hash(my1 ^ hz1);

        const float c001 = LatticeCorner(basis, Hash(mx0 ^ hy01), local - float3(0.0f, 0.0f, 1.0f));
        const float c101 = LatticeCorner(basis, Hash(mx1 ^ hy01), local - float3(1.0f, 0.0f, 1.0f));
        const float c011 = LatticeCorner(basis, Hash(mx0 ^ hy11), local - float3(0.0f, 1.0f, 1.0f));
        const float c111 = LatticeCorner(basis, Hash(mx1 ^ hy11), local - float3(1.0f, 1.0f, 1.0f));
        const float b = LatticeBilinear(float4(c001, c101, c011, c111), fade.xy);
        return lerp(a, b, fade.z);
    }

    NOISE_DIFFERENTIABLE
    float LatticeBasisNoise(uint basis, float3 p, uint seed, int period)
    {
        if (basis == BasisWorley || basis == BasisCellEdge)
        {
            float2 distances = Worley(p, seed, period);
            float value =
                basis == BasisWorley ? saturate(distances.x * 1.2) : saturate((distances.y - distances.x) * 2);
            return value * 2 - 1;
        }
        float value = InterpolateLatticeNoise(basis, p, seed, period);
        return basis == BasisValue ? value : clamp(value * 0.95, -1, 1);
    }

    NOISE_DIFFERENTIABLE
    float Fade(float t)
    {
        return t * t * t * (t * (t * 6 - 15) + 10);
    }

    uint HashXYZ(int x, int y, int z, uint seed)
    {
        return Hash3(int3(x, y, z), seed);
    }

    NOISE_DIFFERENTIABLE
    float Perlin(float x, float y, float z, uint seed, int period)
    {
        return LatticeBasisNoise(BasisPerlin, float3(x, y, z), seed, period);
    }

    NOISE_DIFFERENTIABLE
    float ValueNoise(float x, float y, float z, uint seed, int period)
    {
        return LatticeBasisNoise(BasisValue, float3(x, y, z), seed, period);
    }

    // Compact kernels share a bounded neighborhood and wrapped *hashes*, not wrapped
    // offsets: this is essential to preserve both continuity and tileability.
    NOISE_DIFFERENTIABLE
    float SimplexRaw(float x, float y, float z, uint seed)
    {
        const float skew = (x + y + z) / 3.0f;
        const int i = int(floor(x + skew));
        const int j = int(floor(y + skew));
        const int k = int(floor(z + skew));
        const float unskew = (i + j + k) / 6.0f;
        const float a = x - (i - unskew), b = y - (j - unskew), c = z - (k - unskew);
        const int ix = a >= b && a >= c ? 1 : 0;
        const int iy = b > a && b >= c ? 1 : 0;
        const int iz = c > a && c > b ? 1 : 0;
        const int jx = a >= b || a >= c ? 1 : 0;
        const int jy = b > a || b >= c ? 1 : 0;
        const int jz = c > a || c > b ? 1 : 0;
        float sum = 0;
        [loop]
        for (int corner = 0; corner < 4; ++corner)
        {
            const int dx = corner == 0 ? 0 : (corner == 1 ? ix : (corner == 2 ? jx : 1));
            const int dy = corner == 0 ? 0 : (corner == 1 ? iy : (corner == 2 ? jy : 1));
            const int dz = corner == 0 ? 0 : (corner == 1 ? iz : (corner == 2 ? jz : 1));
            const float px = a - dx + corner / 6.0f;
            const float py = b - dy + corner / 6.0f;
            const float pz = c - dz + corner / 6.0f;
            const float t = max(0.0f, 0.6f - px * px - py * py - pz * pz);
            sum += t * t * t * t * GradientDot(HashXYZ(i + dx, j + dy, k + dz, seed), float3(px, py, pz));
        }
        return clamp(32.0f * sum, -1.0f, 1.0f);
    }

    NOISE_DIFFERENTIABLE
    float Simplex(float x, float y, float z, uint seed, int period)
    {
        if (period <= 0)
        {
            return SimplexRaw(x, y, z, seed);
        }
        // Blend translated simplex fields with quintic weights. Skewed simplex
        // lattice coordinates cannot be wrapped as Cartesian lattice cells.
        const float px = x - NOISE_NO_DIFF_VALUE(floor(x / period)) * period;
        const float py = y - NOISE_NO_DIFF_VALUE(floor(y / period)) * period;
        const float pz = z - NOISE_NO_DIFF_VALUE(floor(z / period)) * period;
        const float u = Fade(px / period);
        const float v = Fade(py / period);
        const float w = Fade(pz / period);
        float sum = 0.0f;
        [loop]
        for (int dz = 0; dz < 2; ++dz)
        {
            const float wz = dz == 0 ? 1.0f - w : w;
            if (wz == 0.0f)
            {
                continue;
            }
            [loop]
            for (int dy = 0; dy < 2; ++dy)
            {
                const float wy = dy == 0 ? 1.0f - v : v;
                if (wy == 0.0f)
                {
                    continue;
                }
                const float wyz = wy * wz;
                [loop]
                for (int dx = 0; dx < 2; ++dx)
                {
                    const float wx = dx == 0 ? 1.0f - u : u;
                    if (wx == 0.0f)
                    {
                        continue;
                    }
                    sum += SimplexRaw(px - dx * period, py - dy * period, pz - dz * period, seed) * wx * wyz;
                }
            }
        }
        return sum;
    }

    NOISE_DIFFERENTIABLE
    float VoronoiCell(float x, float y, float z, uint seed, int period)
    {
        const int ix = int(floor(x)), iy = int(floor(y));
        const int iz = int(floor(z));
        const float localX = x - ix;
        const float localY = y - iy;
        const float localZ = z - iz;
        uint nearestHash = HashXYZ(Wrap(ix, period), Wrap(iy, period), Wrap(iz, period), seed);
        const float centerX = Unit(nearestHash) - localX;
        const float centerY = Unit(Hash(nearestHash ^ NoiseHashConstants::FeatureSeedY)) - localY;
        const float centerZ = Unit(Hash(nearestHash ^ NoiseHashConstants::FeatureSeedZ)) - localZ;
        float nearest = centerX * centerX + centerY * centerY + centerZ * centerZ;
        int nearestOrder = 62; // Center of the original 5x5x5 traversal; preserve ties.
        // Keep the radius-two search, but reject cells whose entire box is farther
        // than an already known feature. No UV quantization or baked image is used.
        [loop]
        for (int dz = -2; dz <= 2; ++dz)
        {
            const float lowerZ = max(0.0f, max(dz - localZ, localZ - (dz + 1)));
            const float distanceZ = lowerZ * lowerZ;
            // A small conservative margin keeps rounded distance bounds from rejecting ties.
            [branch]
            if (distanceZ > nearest + 1e-6f)
            {
                continue;
            }
            const int wrappedZ = Wrap(iz + dz, period);
            const uint zHash = Hash((uint) wrappedZ * NoiseHashConstants::CoordinateMultiplierZ ^ seed);
            [loop]
            for (int dy = -2; dy <= 2; ++dy)
            {
                const float lowerY = max(0.0f, max(dy - localY, localY - (dy + 1)));
                const float distanceYZ = lowerY * lowerY + distanceZ;
                [branch]
                if (distanceYZ > nearest + 1e-6f)
                {
                    continue;
                }
                const int wrappedY = Wrap(iy + dy, period);
                const uint yzHash = Hash((uint) wrappedY * NoiseHashConstants::CoordinateMultiplierY ^ zHash);
                [loop]
                for (int dx = -2; dx <= 2; ++dx)
                {
                    const float lowerX = max(0.0f, max(dx - localX, localX - (dx + 1)));
                    [branch]
                    if (lowerX * lowerX + distanceYZ > nearest + 1e-6f)
                    {
                        continue;
                    }
                    // The Y/Z hash is fixed for this row; reuse it for every X cell.
                    const uint h = Hash((uint) Wrap(ix + dx, period) * NoiseHashConstants::CoordinateMultiplierX ^ yzHash);
                    const float a = (dx - localX) + Unit(h);
                    const float b = (dy - localY) + Unit(Hash(h ^ NoiseHashConstants::FeatureSeedY));
                    const float c = (dz - localZ) + Unit(Hash(h ^ NoiseHashConstants::FeatureSeedZ));
                    const float d = a * a + b * b + c * c;
                    const int order = (dz + 2) * 25 + (dy + 2) * 5 + dx + 2;
                    if (d < nearest || (d == nearest && order < nearestOrder))
                    {
                        nearest = d;
                        nearestHash = h;
                        nearestOrder = order;
                    }
                }
            }
        }
        return Unit(Hash(nearestHash ^ NoiseHashConstants::CellValueSeed)) * 2 - 1;
    }

    NOISE_DIFFERENTIABLE
    float Flow(float x, float y, float z, uint seed, int period, float phase)
    {
        const int ix = int(floor(x));
        const int iy = int(floor(y));
        const int iz = int(floor(z));
        const float a = x - ix;
        const float b = y - iy;
        const float c = z - iz;
        const float u = Fade(a);
        const float v = Fade(b);
        const float w = Fade(c);
        float si = 0.0f;
        float co = 1.0f;
        sincos(phase, si, co);

        const int x0 = Wrap(ix, period);
        const int y0 = Wrap(iy, period);
        const int z0 = Wrap(iz, period);
        int x1 = x0 + 1;
        int y1 = y0 + 1;
        int z1 = z0 + 1;
        if (period > 0)
        {
            if (x1 >= period)
            {
                x1 = 0;
            }
            if (y1 >= period)
            {
                y1 = 0;
            }
            if (z1 >= period)
            {
                z1 = 0;
            }
        }
        const uint mx0 = (uint) x0 * NoiseHashConstants::CoordinateMultiplierX;
        const uint mx1 = (uint) x1 * NoiseHashConstants::CoordinateMultiplierX;
        const uint my0 = (uint) y0 * NoiseHashConstants::CoordinateMultiplierY;
        const uint my1 = (uint) y1 * NoiseHashConstants::CoordinateMultiplierY;

        const uint hz0 = Hash((uint) z0 * NoiseHashConstants::CoordinateMultiplierZ ^ seed);
        const uint hy00 = Hash(my0 ^ hz0);
        const uint hy10 = Hash(my1 ^ hz0);

        const float r00x = co * a + si * b;
        const float r00y = -si * a + co * b;
        const float r10x = co * (a - 1.0f) + si * b;
        const float r10y = -si * (a - 1.0f) + co * b;
        const float r01x = co * a + si * (b - 1.0f);
        const float r01y = -si * a + co * (b - 1.0f);
        const float r11x = co * (a - 1.0f) + si * (b - 1.0f);
        const float r11y = -si * (a - 1.0f) + co * (b - 1.0f);

        const float c000 = GradientDot(Hash(mx0 ^ hy00), float3(r00x, r00y, c));
        const float c100 = GradientDot(Hash(mx1 ^ hy00), float3(r10x, r10y, c));
        const float c010 = GradientDot(Hash(mx0 ^ hy10), float3(r01x, r01y, c));
        const float c110 = GradientDot(Hash(mx1 ^ hy10), float3(r11x, r11y, c));
        const float slice0 = LatticeBilinear(float4(c000, c100, c010, c110), float2(u, v));
        if (w == 0.0f)
        {
            return clamp(slice0 * 0.95f, -1.0f, 1.0f);
        }

        const uint hz1 = Hash((uint) z1 * NoiseHashConstants::CoordinateMultiplierZ ^ seed);
        const uint hy01 = Hash(my0 ^ hz1);
        const uint hy11 = Hash(my1 ^ hz1);
        const float c1 = c - 1.0f;
        const float c001 = GradientDot(Hash(mx0 ^ hy01), float3(r00x, r00y, c1));
        const float c101 = GradientDot(Hash(mx1 ^ hy01), float3(r10x, r10y, c1));
        const float c011 = GradientDot(Hash(mx0 ^ hy11), float3(r01x, r01y, c1));
        const float c111 = GradientDot(Hash(mx1 ^ hy11), float3(r11x, r11y, c1));
        const float slice1 = LatticeBilinear(float4(c001, c101, c011, c111), float2(u, v));
        return clamp(lerp(slice0, slice1, w) * 0.95f, -1.0f, 1.0f);
    }

    NOISE_DIFFERENTIABLE
    float3 PerlinDerivative(float3 p, uint seed, int period)
    {
        const int3 cell = int3(floor(p));
        const float3 local = p - cell;
        const float3 fade = LatticeFade(local);
        const float3 edge = local * (1.0f - local);
        const float3 slope = 30.0f * edge * edge;

        const int x0 = Wrap(cell.x, period);
        const int y0 = Wrap(cell.y, period);
        const int z0 = Wrap(cell.z, period);
        int x1 = x0 + 1;
        int y1 = y0 + 1;
        int z1 = z0 + 1;
        if (period > 0)
        {
            if (x1 >= period)
            {
                x1 = 0;
            }
            if (y1 >= period)
            {
                y1 = 0;
            }
            if (z1 >= period)
            {
                z1 = 0;
            }
        }
        const uint mx[2] = {
            (uint) x0 * NoiseHashConstants::CoordinateMultiplierX,
            (uint) x1 * NoiseHashConstants::CoordinateMultiplierX
        };
        const uint my[2] = {
            (uint) y0 * NoiseHashConstants::CoordinateMultiplierY,
            (uint) y1 * NoiseHashConstants::CoordinateMultiplierY
        };
        const uint mz[2] = {
            (uint) z0 * NoiseHashConstants::CoordinateMultiplierZ,
            (uint) z1 * NoiseHashConstants::CoordinateMultiplierZ
        };

        float value = 0.0f;
        float3 derivative = 0.0f;
        const int zSliceCount = (fade.z == 0.0f && slope.z == 0.0f) ? 1 : 2;
        [loop]
        NOISE_DIFF_MAX_ITERS(2)
        for (int dz = 0; dz < zSliceCount; ++dz)
        {
            const uint hz = Hash(mz[dz] ^ seed);
            const float wz = dz == 0 ? 1.0f - fade.z : fade.z;
            const float sz = (dz == 0 ? -1.0f : 1.0f) * slope.z;
            const float oz = local.z - dz;
            [loop]
            for (int dy = 0; dy < 2; ++dy)
            {
                const uint hyz = Hash(my[dy] ^ hz);
                const float wy = dy == 0 ? 1.0f - fade.y : fade.y;
                const float sy = (dy == 0 ? -1.0f : 1.0f) * slope.y;
                const float oy = local.y - dy;
                [loop]
                for (int dx = 0; dx < 2; ++dx)
                {
                    const uint h = Hash(mx[dx] ^ hyz);
                    const float3 gradient = GradientVector(h);
                    const float ox = local.x - dx;
                    const float g = dot(gradient, float3(ox, oy, oz));
                    const float wx = dx == 0 ? 1.0f - fade.x : fade.x;
                    const float sx = (dx == 0 ? -1.0f : 1.0f) * slope.x;
                    const float weight = wx * wy * wz;
                    value += g * weight;
                    derivative += gradient * weight + g * float3(sx * wy * wz, sy * wx * wz, sz * wx * wy);
                }
            }
        }

        if (abs(value * 0.95f) >= 1.0f)
        {
            return 0.0f;
        }
        return derivative * 0.95f;
    }

    NOISE_DIFFERENTIABLE
    float3 CurlVector(float x, float y, float z, uint seed, int period)
    {
        // Curl of three independent scalar potentials.
        const uint sy = seed ^ NoiseHashConstants::FeatureSeedY, sz = seed ^ NoiseHashConstants::FeatureSeedZ;
        const float3 p = float3(x, y, z);
        const float3 gradientX = PerlinDerivative(p, seed, period);
        const float3 gradientY = PerlinDerivative(p, sy, period);
        const float3 gradientZ = PerlinDerivative(p, sz, period);
        return float3(gradientZ.y - gradientY.z, gradientX.z - gradientZ.x, gradientY.x - gradientX.y);
    }

    NOISE_DIFFERENTIABLE
    float Spectral(float x, float y, float z, uint seed, int period, bool harmonic)
    {
        const float tau = 6.28318530718f;
        float sum = 0.0f;
        float norm = 0.0f;
        // No spatial lattice. Integer wavevectors for periodic synthesis, random
        // continuous wavevectors otherwise. Harmonic uses one fundamental + overtones.
        if (harmonic)
        {
            const uint fundamental = Hash(seed);
            float a = Unit(fundamental) * 2.0f - 1.0f;
            float b = Unit(Hash(fundamental ^ NoiseHashConstants::FeatureSeedY)) * 2.0f - 1.0f;
            float c = Unit(Hash(fundamental ^ NoiseHashConstants::FeatureSeedZ)) * 2.0f - 1.0f;
            if (period > 0)
            {
                const float invPeriod = 1.0f / period;
                a = NOISE_NO_DIFF_VALUE(floor(a * period + 0.5f)) * invPeriod;
                b = NOISE_NO_DIFF_VALUE(floor(b * period + 0.5f)) * invPeriod;
                c = NOISE_NO_DIFF_VALUE(floor(c * period + 0.5f)) * invPeriod;
                if (a == 0.0f && b == 0.0f && c == 0.0f)
                {
                    a = invPeriod;
                }
            }
            const float basePhase = tau * (a * x + b * y + c * z);
            [loop]
            for (int wave = 0; wave < 16; ++wave)
            {
                const float multiple = float(wave + 1);
                const float amplitude = 1.0f / (multiple * multiple);
                const float phase = tau * Unit(Hash(seed + uint(wave) * NoiseHashConstants::SpectralPhaseStride));
                sum += sin(multiple * basePhase + phase) * amplitude;
                norm += amplitude;
            }
            return sum / norm;
        }
        const float invPeriod = period > 0 ? (1.0f / period) : 0.0f;
        [loop]
        for (int wave = 0; wave < 16; ++wave)
        {
            const uint h = Hash(seed + uint(wave) * NoiseHashConstants::SpectralWaveStride);
            float a = Unit(h) * 2.0f - 1.0f;
            float b = Unit(Hash(h ^ NoiseHashConstants::FeatureSeedY)) * 2.0f - 1.0f;
            float c = Unit(Hash(h ^ NoiseHashConstants::FeatureSeedZ)) * 2.0f - 1.0f;
            if (period > 0)
            {
                a = NOISE_NO_DIFF_VALUE(floor(a * period + 0.5f)) * invPeriod;
                b = NOISE_NO_DIFF_VALUE(floor(b * period + 0.5f)) * invPeriod;
                c = NOISE_NO_DIFF_VALUE(floor(c * period + 0.5f)) * invPeriod;
                if (a == 0.0f && b == 0.0f && c == 0.0f)
                {
                    a = invPeriod;
                }
            }
            const float phase = tau * Unit(Hash(seed + uint(wave) * NoiseHashConstants::SpectralPhaseStride));
            sum += sin(tau * (a * x + b * y + c * z) + phase);
            norm += 1.0f;
        }
        return sum / norm;
    }

    NOISE_DIFFERENTIABLE
    float CompactWavelet(float r2)
    {
        // Laplacian of the compact radial bump (1-r^2)^5 in 3D, rescaled.
        // Its integral is zero; both value and slope vanish at the support boundary.
        const float t = max(0.0f, 1.0f - r2);
        return t * t * t * (1.0f - (11.0f / 3.0f) * r2);
    }

    NOISE_DIFFERENTIABLE
    float KernelNoise(uint basis, float x, float y, float z, uint seed, int period, float direction, float anisotropy,
                      float kernelFrequency, float phase)
    {
        const float tau = 6.28318530718f;
        const int ix = int(floor(x));
        const int iy = int(floor(y));
        const int iz = int(floor(z));
        const float localX = x - ix;
        const float localY = y - iy;
        const float localZ = z - iz;
        float real = 0.0f;
        float imaginary = 0.0f;
        float spots = 0.0f;
        const float stretch = clamp(anisotropy, 1.0f, 8.0f);
        const float frequency = clamp(kernelFrequency, 0.25f, 8.0f);
        const bool directed = basis == BasisAnisotropicGabor || basis == BasisPhasor;
        const float transverseStretch = directed ? stretch : 1.0f;
        float dirSin = 0.0f;
        float dirCos = 1.0f;
        if (directed)
        {
            sincos(direction, dirSin, dirCos);
        }
        const uint mx[3] = {
            (uint) Wrap(ix - 1, period) * NoiseHashConstants::CoordinateMultiplierX,
            (uint) Wrap(ix, period) * NoiseHashConstants::CoordinateMultiplierX,
            (uint) Wrap(ix + 1, period) * NoiseHashConstants::CoordinateMultiplierX
        };
        const uint my[3] = {
            (uint) Wrap(iy - 1, period) * NoiseHashConstants::CoordinateMultiplierY,
            (uint) Wrap(iy, period) * NoiseHashConstants::CoordinateMultiplierY,
            (uint) Wrap(iy + 1, period) * NoiseHashConstants::CoordinateMultiplierY
        };
        // localZ == 0 の 2D UV 評価では dz == +1 のインパルスは必ず |c| >= 1 となり r2 >= 1 で棄却される。
        const int maxDz = (localZ == 0.0f) ? 0 : 1;
        [loop]
        NOISE_DIFF_MAX_ITERS(3)
        for (int dz = -1; dz <= maxDz; ++dz)
        {
            const uint hz = Hash((uint) Wrap(iz + dz, period) * NoiseHashConstants::CoordinateMultiplierZ ^ seed);
            [loop]
            for (int dy = -1; dy <= 1; ++dy)
            {
                const uint hyz = Hash(my[dy + 1] ^ hz);
                [loop]
                for (int dx = -1; dx <= 1; ++dx)
                {
                    const uint cellHash = Hash(mx[dx + 1] ^ hyz);
                    // Two stratified random impulses per cell: bounded work and no empty support holes.
                    [loop]
                    for (int impulse = 0; impulse < 2; ++impulse)
                    {
                        const uint h = Hash(cellHash + uint(impulse) * NoiseHashConstants::SequenceMultiplier);
                        const float a = (localX - dx) - Unit(h);
                        const float b = (localY - dy) - Unit(Hash(h ^ NoiseHashConstants::FeatureSeedY));
                        const float c = (localZ - dz) - Unit(Hash(h ^ NoiseHashConstants::FeatureSeedZ));
                        const float r2 = a * a + b * b + c * c;
                        if (r2 >= 1.0f)
                        {
                            continue;
                        }
                        const float t = 1.0f - r2;
                        const float weight = Unit(Hash(h ^ NoiseHashConstants::CellValueSeed)) * 2.0f - 1.0f;
                        if (basis == BasisWavelet)
                        {
                            real += weight * CompactWavelet(r2);
                            continue;
                        }
                        if (basis == BasisSparseConvolution)
                        {
                            real += weight * t * t * t;
                            continue;
                        }
                        if (basis == BasisSpot)
                        {
                            const float radius = 0.2f + 0.35f * Unit(Hash(h ^ NoiseHashConstants::FeatureRadiusSeed));
                            spots = max(spots, 1.0f - Smooth(radius * 0.6f, radius, sqrt(r2)));
                            continue;
                        }
                        float sinAngle = dirSin;
                        float cosAngle = dirCos;
                        if (!directed)
                        {
                            const float angle = tau * Unit(Hash(h ^ NoiseHashConstants::FeatureRadiusSeed));
                            sincos(angle, sinAngle, cosAngle);
                        }
                        const float along = a * cosAngle + b * sinAngle;
                        const float across = -a * sinAngle + b * cosAngle;
                        const float envelope =
                            exp(-4.0f * (along * along + across * across * transverseStretch + c * c)) * t * t;
                        const float theta = tau * frequency * along + phase + tau * Unit(Hash(h ^ NoiseHashConstants::FeaturePhaseSeed));
                        if (basis == BasisLocalRandom)
                        {
                            // Local random-phase synthesis with multiple independent frequencies.
                            real += envelope * (cos(theta) + 0.5f * cos(theta * 1.93f + h % 17u));
                        }
                        else if (basis == BasisPhasor)
                        {
                            float sinTheta = 0.0f;
                            float cosTheta = 1.0f;
                            sincos(theta, sinTheta, cosTheta);
                            real += envelope * cosTheta;
                            imaginary += envelope * sinTheta;
                        }
                        else
                        {
                            real += envelope * cos(theta);
                        }
                    }
                }
            }
        }
        if (basis == BasisSpot)
        {
            return spots * 2.0f - 1.0f;
        }
        if (basis == BasisPhasor)
        {
            return real / sqrt(max(real * real + imaginary * imaginary, 1e-12f));
        }
        return real / (1.0f + abs(real));
    }

    NOISE_DIFFERENTIABLE
    float BasisNoiseConfigured(uint basis, float x, float y, float z, uint seed, int period, float direction,
                               float anisotropy, float kernelFrequency, float phase)
    {
        switch (basis)
        {
            case BasisValue:
                return ValueNoise(x, y, z, seed, period);
            case BasisWorley:
            case BasisCellEdge:
                return LatticeBasisNoise(basis, float3(x, y, z), seed, period);
            case BasisWhite:{
                    const int ix = int(floor(x)), iy = int(floor(y));
                    const int iz = int(floor(z));
                    const uint cell = HashXYZ(Wrap(ix, period), Wrap(iy, period), Wrap(iz, period), seed);
                    return Unit(HashXYZ(int((x - ix) * 256), int((y - iy) * 256), int((z - iz) * 256), cell)) * 2 - 1;
                }
            case BasisSimplex:
                return Simplex(x, y, z, seed, period);
            case BasisVoronoi:
                return VoronoiCell(x, y, z, seed, period);
            case BasisCell:
                return Unit(HashXYZ(Wrap(int(floor(x)), period), Wrap(int(floor(y)), period),
                                    Wrap(int(floor(z)), period), seed)) *
                           2 -
                       1;
            case BasisGabor:
            case BasisAnisotropicGabor:
            case BasisWavelet:
            case BasisSparseConvolution:
            case BasisSpot:
            case BasisLocalRandom:
            case BasisPhasor:
                return KernelNoise(basis, x, y, z, seed, period, direction, anisotropy, kernelFrequency, phase);
            case BasisCurl:{
                    const float3 curl = CurlVector(x, y, z, seed, period);
                    return curl[2] / (1.0f + abs(curl[2]));
                }
            case BasisValueGradient:
                return 0.5f * (ValueNoise(x, y, z, seed, period) + Perlin(x, y, z, seed, period));
            case BasisChevron:{
                    const float tau = 6.28318530718f;
                    const float offset = Unit(Hash(seed));
                    const float v = y + offset;
                    const float chevronWave = abs((v - NOISE_NO_DIFF_VALUE(floor(v))) * 2 - 1);
                    return sin(tau * (x + chevronWave + offset + phase / tau));
                }
            case BasisLatticeFree:
            case BasisHarmonic:
                return Spectral(x, y, z, seed, period, basis == BasisHarmonic);
            case BasisFlow:
                return Flow(x, y, z, seed, period, phase);
            case BasisRidged:
                return 1.0f - 2.0f * abs(Perlin(x, y, z, seed, period));
            default:
                return Perlin(x, y, z, seed, period);
        }
    }

    NOISE_DIFFERENTIABLE
    float BasisNoise(uint basis, float3 p, uint seed, int period)
    {
        return BasisNoiseConfigured(basis, p.x, p.y, p.z, seed, period, 0, 4, 2, 0);
    }

    // footprint：1 画素あたりの p の変化量（0 = 帯域制限なし。従来どおり）。
    // FBm だけ、1 画素に 1 周期以上入るオクターブは平均（0）に置き換えて評価を省く（0.5〜1 周期でフェード）。
    // 勾配ノイズの平均は 0 なので、画素内で平均した値と同じになり、ちらつき（エイリアス）も減る。
    // 正規化（norm）には全オクターブの振幅を足すので、明るさは変わらない
    // derivativeFootprint：勾配版（自動微分）だけが使う、中心差分の半ステップ（p 単位）。値には影響しない
    NOISE_DIFFERENTIABLE
    float FractalSum(float3 p, uint basis, uint fractal, uint seed, bool tileable, NoiseSettings settings,
                     NOISE_NO_DIFF float footprint = 0.0f,
                     NOISE_NO_DIFF float derivativeFootprint = 0.0f)
    {
        float frequency = max(settings.Frequency, 0.001);
        // CPU round uses half-away-from-zero; tile frequencies are positive.
        float lacunarity = tileable ? max(1.0, NOISE_NO_DIFF_VALUE(floor(settings.Lacunarity + 0.5))) : settings.Lacunarity;
        float amplitude = 1;
        float sum = 0;
        float norm = 0;
        float weight = 1;
        // Keep the full basis evaluator at one call site, including unfractalized noise.
        int octaveCount = fractal == FractalNone ? 1 : clamp(settings.Octaves, 1, 12);
        MG_NOISE_OCTAVE_LOOP
        NOISE_DIFF_MAX_ITERS(12)
        for (int octave = 0; octave < octaveCount; ++octave)
        {
            int period = tileable ? max(1, (int) floor(frequency + 0.5)) : 0;
            float scale = tileable ? (float) period : frequency;
            float bandFade = 1.0f;
            if (footprint > 0.0f && fractal == FractalFBm)
            {
                bandFade = saturate(2.0f - 2.0f * scale * footprint);
                if (bandFade <= 0.0f)
                {
                    norm += amplitude;
                    amplitude *= settings.Gain;
                    frequency *= lacunarity;
                    continue;
                }
            }
            float n =
                BasisNoiseConfigured(basis, p.x * scale, p.y * scale, p.z * scale, Hash(seed + octave * int(NoiseHashConstants::SpectralWaveStride)), period,
                                     settings.Direction, settings.Anisotropy, settings.KernelFrequency, settings.Phase);
            n = NOISE_BAND_LIMIT_DERIVATIVE(n, scale * derivativeFootprint);
            switch (fractal)
            {
                case FractalRidged:
                    n = settings.RidgeOffset - abs(n);
                    n *= n * weight;
                    weight = saturate(n * 2);
                    sum += n * amplitude;
                    break;
                case FractalMultifractal:
                    weight *= 1.0 + n * amplitude;
                    sum = weight - 1.0;
                    break;
                case FractalHeterogeneous:{
                        float signal = (n + settings.RidgeOffset) * amplitude;
                        sum += octave == 0 ? signal : signal * sum;
                        break;
                    }
                case FractalBillow:
                    sum += (abs(n) * 2 - 1) * amplitude;
                    break;
                case FractalTurbulence:
                    sum += abs(n) * amplitude;
                    break;
                case FractalHybrid:{
                        float signal = (n + settings.RidgeOffset * 0.7) * amplitude;
                        sum += octave == 0 ? signal : signal * min(weight, 1.0);
                        weight = min(weight * signal * 2, 1.0);
                        break;
                    }
                default:
                    sum += n * amplitude * bandFade;
                    break;
            }
            norm += amplitude;
            amplitude *= settings.Gain;
            frequency *= lacunarity;
        }
        if (fractal == FractalNone)
        {
            return saturate(sum * 0.5 + 0.5);
        }
        float value = sum / max(norm, 1e-5);
        switch (fractal)
        {
            case FractalRidged:
                return saturate(value / max(settings.RidgeOffset * settings.RidgeOffset, 0.25));
            case FractalTurbulence:
                return saturate(value * 1.6);
            case FractalHybrid:
                return saturate(value * 0.8);
            case FractalMultifractal:
                return saturate(0.5 + 0.5 * sum / (1.0 + abs(sum)));
            case FractalHeterogeneous:
                return saturate(sum / (1.0 + abs(sum)));
            default:
                return saturate(value * 0.8 + 0.5);
        }
    }

    NOISE_DIFFERENTIABLE
    float Noise(float3 p, uint basis, uint fractal, uint seed, NoiseSettings settings, NOISE_NO_DIFF float footprint = 0.0f,
                NOISE_NO_DIFF float derivativeFootprint = 0.0f)
    {
        bool tileable = settings.Tileable != 0;
        bool domainWarp = fractal == FractalDomainWarp;
        int sampleCount = domainWarp ? 3 : 1;
        float2 warp = 0;
        float result = 0;
        // Share the basis evaluator across the two warp samples and the final sample.
        MG_NOISE_OCTAVE_LOOP
        NOISE_DIFF_MAX_ITERS(3)
        for (int sampleIndex = 0; sampleIndex < sampleCount; ++sampleIndex)
        {
            float3 position = p;
            uint sampleSeed = seed;
            uint sampleFractal = fractal;
            if (domainWarp)
            {
                sampleFractal = FractalFBm;
                if (sampleIndex == 0)
                {
                    position += float3(5.2, 1.3, 2.7);
                }
                else if (sampleIndex == 1)
                {
                    position += float3(1.7, 9.2, 4.1);
                    sampleSeed ^= NoiseHashConstants::SequenceMultiplier;
                }
                else
                {
                    float scale = settings.WarpStrength / max(settings.Frequency, 0.001);
                    position += float3(warp.x, warp.y, (warp.x - warp.y) * 0.5) * scale;
                }
            }
            result = FractalSum(position, basis, sampleFractal, sampleSeed, tileable, settings, footprint, derivativeFootprint);
            if (sampleIndex == 0)
            {
                warp.x = result * 2 - 1;
            }
            if (sampleIndex == 1)
            {
                warp.y = result * 2 - 1;
            }
        }
        return result;
    }

}

// 2D gradient noise used by vertex deformation.
namespace DeformationNoise
{
    uint NoiseHash(int2 cell, uint seed)
    {
        uint value = uint(cell.x) * NoiseHashConstants::SequenceMultiplier ^ uint(cell.y) * NoiseHashConstants::DeformationMultiplierY ^ seed;
        value ^= value >> NoiseHashConstants::MixShiftFirst;
        value *= NoiseHashConstants::MixMultiplierA;
        value ^= value >> NoiseHashConstants::MixShiftSecond;
        value *= NoiseHashConstants::MixMultiplierB;
        return value ^ (value >> NoiseHashConstants::MixShiftFirst);
    }

    float Gradient(int2 cell, float2 delta, uint seed)
    {
        switch (NoiseHash(cell, seed) & 7u)
        {
            case 0:
                return delta.x;
            case 1:
                return -delta.x;
            case 2:
                return delta.y;
            case 3:
                return -delta.y;
            case 4:
                return (delta.x + delta.y) * 0.70710678118f;
            case 5:
                return (delta.x - delta.y) * 0.70710678118f;
            case 6:
                return (-delta.x + delta.y) * 0.70710678118f;
            default:
                return (-delta.x - delta.y) * 0.70710678118f;
        }
    }

    float Perlin(float2 position, float frequency, uint seed)
    {
        position = clamp(position * clamp(frequency, 0.0001f, 2.0f), -10000.0f, 10000.0f);
        int2 cell = int2(floor(position));
        float2 local = position - cell;
        float2 weight = local * local * local * (local * (local * 6.0f - 15.0f) + 10.0f);
        float low =
            lerp(Gradient(cell, local, seed), Gradient(cell + int2(1, 0), local - float2(1, 0), seed), weight.x);
        float high = lerp(Gradient(cell + int2(0, 1), local - float2(0, 1), seed),
                          Gradient(cell + int2(1, 1), local - 1.0f, seed), weight.x);
        return clamp(lerp(low, high, weight.y) * 1.41421356237f, -1.0f, 1.0f);
    }

}

// Periodic cloud volume noise.
// 格子ハッシュは整数座標をラップするため、テクスチャは周期的になる。
uint CloudHash(uint value)
{
    value ^= value >> NoiseHashConstants::MixShiftFirst;
    value *= NoiseHashConstants::MixMultiplierA;
    value ^= value >> NoiseHashConstants::MixShiftSecond;
    value *= NoiseHashConstants::MixMultiplierB;
    return value ^ (value >> NoiseHashConstants::MixShiftFirst);
}

uint LatticeHash(int3 cell, int period, uint seed)
{
    // 負の格子セルを含め、全オクターブの周期は 2 のべき乗。
    uint3 wrapped = uint3(cell) & uint(period - 1);
    return CloudHash(wrapped.x * NoiseHashConstants::CloudMultiplierX ^ wrapped.y * NoiseHashConstants::CloudMultiplierY ^ wrapped.z * NoiseHashConstants::CloudMultiplierZ ^ seed);
}

float3 HashVector(uint value)
{
    return float3(CloudHash(value), CloudHash(value + NoiseHashConstants::VectorOffsetY), CloudHash(value + NoiseHashConstants::VectorOffsetZ)) / NoiseHashConstants::HashToUnit32Scale;
}

float PeriodicPerlin(float3 uv, int period, uint seed)
{
    float3 p = uv * period;
    int3 cell = int3(floor(p));
    float3 f = frac(p);
    float3 blend = f * f * f * (f * (f * 6 - 15) + 10);
    float result = 0;
    [unroll]
    for (int z = 0; z < 2; ++z)
    {
        [unroll]
        for (int y = 0; y < 2; ++y)
        {
            [unroll]
            for (int x = 0; x < 2; ++x)
            {
                int3 corner = int3(x, y, z);
                float3 gradient = HashVector(LatticeHash(cell + corner, period, seed)) * 2 - 1;
                gradient *= rsqrt(max(dot(gradient, gradient), 0.0001));
                float3 weight = lerp(1 - blend, blend, float3(corner));
                result += dot(gradient, f - corner) * weight.x * weight.y * weight.z;
            }
        }
    }
    return saturate(result * 0.75 + 0.5);
}

float PeriodicWorley(float3 uv, int period, uint seed)
{
    const float3 p = uv * period;
    const int3 cell = int3(floor(p));
    const float3 local = p - cell;
    const uint mask = uint(period - 1);
    const uint mx[3] = {
        (uint(cell.x - 1) & mask) * NoiseHashConstants::CloudMultiplierX,
        (uint(cell.x) & mask) * NoiseHashConstants::CloudMultiplierX,
        (uint(cell.x + 1) & mask) * NoiseHashConstants::CloudMultiplierX
    };
    const uint my[3] = {
        (uint(cell.y - 1) & mask) * NoiseHashConstants::CloudMultiplierY,
        (uint(cell.y) & mask) * NoiseHashConstants::CloudMultiplierY,
        (uint(cell.y + 1) & mask) * NoiseHashConstants::CloudMultiplierY
    };
    float nearest = 3.0f;
    [loop]
    for (int z = -1; z <= 1; ++z)
    {
        const uint zTerm = ((uint(cell.z + z) & mask) * NoiseHashConstants::CloudMultiplierZ) ^ seed;
        [loop]
        for (int y = -1; y <= 1; ++y)
        {
            const uint yzTerm = my[y + 1] ^ zTerm;
            [loop]
            for (int x = -1; x <= 1; ++x)
            {
                const int3 offset = int3(x, y, z);
                const float3 delta = (offset - local) + HashVector(CloudHash(mx[x + 1] ^ yzTerm));
                nearest = min(nearest, dot(delta, delta));
            }
        }
    }
    return saturate(sqrt(nearest));
}

float WorleyFbm(float3 uv, uint seed)
{
    return PeriodicWorley(uv, 4, seed) * 0.625 + PeriodicWorley(uv, 8, seed + 1) * 0.25 +
           PeriodicWorley(uv, 16, seed + 2) * 0.125;
}

float Hash13Common(float3 p)
{
    p = frac(p * NoiseHashConstants::HashFloatMultiplier);
    p += dot(p, p.yzx + NoiseHashConstants::HashFloatOffset);
    return frac((p.x + p.y) * p.z);
}

float ValueNoiseCommon(float3 p)
{
    float3 i = floor(p);
    float3 f = frac(p);
    f = f * f * (3.0f - 2.0f * f);

    float n000 = Hash13Common(i + float3(0.0f, 0.0f, 0.0f));
    float n100 = Hash13Common(i + float3(1.0f, 0.0f, 0.0f));
    float n010 = Hash13Common(i + float3(0.0f, 1.0f, 0.0f));
    float n110 = Hash13Common(i + float3(1.0f, 1.0f, 0.0f));
    float n001 = Hash13Common(i + float3(0.0f, 0.0f, 1.0f));
    float n101 = Hash13Common(i + float3(1.0f, 0.0f, 1.0f));
    float n011 = Hash13Common(i + float3(0.0f, 1.0f, 1.0f));
    float n111 = Hash13Common(i + float3(1.0f, 1.0f, 1.0f));

    float nx00 = lerp(n000, n100, f.x);
    float nx10 = lerp(n010, n110, f.x);
    float nx01 = lerp(n001, n101, f.x);
    float nx11 = lerp(n011, n111, f.x);
    float nxy0 = lerp(nx00, nx10, f.y);
    float nxy1 = lerp(nx01, nx11, f.y);
    return lerp(nxy0, nxy1, f.z);
}

// Screen-space hashes for weather, lens effects and contact shadow sampling.
float Hash21(float2 p)
{
    float3 p3 = frac(float3(p.xyx) * NoiseHashConstants::HashFloatMultiplier);
    p3 += dot(p3, p3.yzx + NoiseHashConstants::HashFloatOffset);
    return frac((p3.x + p3.y) * p3.z);
}

float ContactShadowPixelNoise(float2 pixelPosition)
{
    return frac(NoiseHashConstants::ContactShadowMultiplier * frac(dot(pixelPosition, float2(NoiseHashConstants::ContactShadowDotX, NoiseHashConstants::ContactShadowDotY))));
}

float WeatherValueNoise(float2 p)
{
    float2 i = floor(p);
    float2 f = frac(p);
    float2 u = f * f * (3.0f - 2.0f * f);
    return lerp(lerp(Hash21(i), Hash21(i + float2(1, 0)), u.x),
                lerp(Hash21(i + float2(0, 1)), Hash21(i + float2(1, 1)), u.x), u.y);
}

float WeatherFbm(float2 p)
{
    return WeatherValueNoise(p) * 0.55f + WeatherValueNoise(p * 2.03f + 7.1f) * 0.3f +
           WeatherValueNoise(p * 4.11f + 3.7f) * 0.15f;
}

#endif
