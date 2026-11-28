cbuffer StepConstants : register(b0)
{
    uint Width;
    uint SourceIndex;
    uint Reset;
    uint Preview;
    float SourceAmplitude;
    float HScale;
    float EScale;
    float Padding;
};

StructuredBuffer<float3> Previous : register(t0); // E_z, H_x, H_y
RWStructuredBuffer<float3> Next : register(u0);
RWStructuredBuffer<float> Readout : register(u1);
groupshared float Energy[64];

float3 OldField(uint index)
{
    float3 field = 0.0;
    if (!Reset)
    {
        field = Previous[index];
    }
    if (index == SourceIndex)
    {
        field.x += SourceAmplitude;
    }
    return field;
}

[numthreads(8, 8, 1)]
void main(uint3 cell : SV_DispatchThreadID, uint3 group : SV_GroupID, uint local : SV_GroupIndex)
{
    const uint index = cell.y * Width + cell.x;
    if (Preview)
    {
        const float3 field = Previous[index];
        const uint side = Width / 2;
        if ((cell.x & 1) && (cell.y & 1))
        {
            Readout[(cell.y / 2) * side + cell.x / 2] = field.x;
        }
        Energy[local] = 8.8541878128e-12 * field.x * field.x +
                        1.25663706212e-6 * dot(field.yz, field.yz);
        GroupMemoryBarrierWithGroupSync();
        for (uint stride = 32; stride > 0; stride >>= 1)
        {
            if (local < stride)
            {
                Energy[local] += Energy[local + stride];
            }
            GroupMemoryBarrierWithGroupSync();
        }
        if (local == 0)
        {
            Readout[side * side + group.y * (Width / 8) + group.x] = Energy[0];
        }
        return;
    }

    // Advance H at this cell and at its two incoming faces, then use their curl to advance E.
    // All reads are from the previous step, including the soft electric source.
    float3 field = OldField(index);
    if (cell.y + 1 < Width)
    {
        field.y -= HScale * (OldField(index + Width).x - field.x);
    }
    if (cell.x + 1 < Width)
    {
        field.z += HScale * (OldField(index + 1).x - field.x);
    }
    if (cell.x > 0 && cell.y > 0 && cell.x + 1 < Width && cell.y + 1 < Width)
    {
        const float3 west = OldField(index - 1);
        const float3 north = OldField(index - Width);
        const float hyWest = west.z + HScale * (field.x - west.x);
        const float hxNorth = north.y - HScale * (field.x - north.x);
        field.x += EScale * ((field.z - hyWest) - (field.y - hxNorth));
    }
    Next[index] = field;
}
