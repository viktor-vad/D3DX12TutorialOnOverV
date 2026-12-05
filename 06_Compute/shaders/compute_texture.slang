
struct PSInput
{
    float4 position : SV_POSITION;
    float2 texcoord : TEXCOORD0;
};

Texture2D<float> Texture : register(t0);
Texture1D<float4> LUT : register(t1);

SamplerState Sampler : register(s0);

[shader("vertex")]
PSInput VSMain(uint vertexID : SV_VertexID)
{
    static const float2 vertices[3] = {
        float2(-1.0f, -1.0f),
        float2(-1.0f, 3.0f),
        float2(3.0f, -1.0f)
    };
    
    PSInput output;
    output.position = float4(vertices[vertexID], 0.0f, 1.0f);
    output.texcoord = vertices[vertexID];
    return output;
}

float4 applyLUT(float value)
{
    uint width, lodUnused;
    LUT.GetDimensions(0, width, lodUnused);

    float rWidth = 1.0f / width;
    return LUT.Sample(Sampler, value * (1.0 - rWidth) + 0.5 * rWidth);
}

[shader("pixel")]
float4 PSMain(float4 PixelPosition: SV_Position) : SV_TARGET
{
    return applyLUT(Texture.Load(int3(
        int(floor(PixelPosition.x)), int(floor(PixelPosition.y)), 0)));
}
