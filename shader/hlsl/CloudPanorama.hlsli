#ifndef CLOUD_PANORAMA_HLSLI
#define CLOUD_PANORAMA_HLSLI
// 反射用の雲パノラマ：カメラ位置から全方向へ雲を積分した八面体マップ（CloudRenderer が作る）。
//   rgb = 雲と、その手前の高さフォグ・大気のかすみによる散乱（CloudCompositePS が画面へ足す値と同じ）
//   a   = 雲の不透明度（1 - 透過率）。未作成や雲が無効のときの null SRV（0）が「雲なし」になる向きにしている。
// 空と合わせるときは sky * (1 - a) + rgb。
// 書き込み側（CloudPanoramaPS）と読み出し側（RayReflectionsCS）で同じ写像を使う。資源の宣言は持たない。

// CloudRenderer の kPanoramaSize と一致させる（八面体マップ 1 辺のテクセル数）。
static const uint kCloudPanoramaSize = 256;

float2 CloudPanoramaOctSign(float2 value)
{
    return float2(value.x >= 0.0f ? 1.0f : -1.0f, value.y >= 0.0f ? 1.0f : -1.0f);
}

// 方向 → UV。上半球（+Y）を中央の菱形に置き、継ぎ目は下半球の外周に寄せる。
float2 CloudPanoramaUv(float3 direction)
{
    const float3 octahedron = direction / max(abs(direction.x) + abs(direction.y) + abs(direction.z), 1e-6f);
    float2 folded = octahedron.xz;
    if (octahedron.y < 0.0f)
    {
        folded = (1.0f - abs(folded.yx)) * CloudPanoramaOctSign(folded);
    }
    return folded * 0.5f + 0.5f;
}

// UV → 方向（CloudPanoramaUv の逆写像）。
float3 CloudPanoramaDirection(float2 uv)
{
    const float2 folded = uv * 2.0f - 1.0f;
    float3 direction = float3(folded.x, 1.0f - abs(folded.x) - abs(folded.y), folded.y);
    if (direction.y < 0.0f)
    {
        direction.xz = (1.0f - abs(direction.zx)) * CloudPanoramaOctSign(direction.xz);
    }
    return normalize(direction);
}
#endif
