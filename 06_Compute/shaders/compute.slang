RWTexture2D<float> texture : register(u0);

struct ViewParameters
{
    uint width;
    uint height;
    float2 NDC2World_rows[3];
    float3x2 NDC2World()
    {
        return float3x2(NDC2World_rows[0].xy, NDC2World_rows[1].xy, NDC2World_rows[2].xy);
    }
};

struct LissajousParameters
{
    float a;
    float b;
    float ElapsedTimeInSec;
};

struct CSConstants
{
    ViewParameters view;
    LissajousParameters lissajous;
};

StructuredBuffer<CSConstants> cb : register(t0);

static constexpr float PI = 3.14159265359;

float2 LissajousCurve(float t)
{
    const float a = cb[0].lissajous.a;
    const float b = cb[0].lissajous.b;
    const float delta = cb[0].lissajous.ElapsedTimeInSec / (2.0 * PI);

    return float2(a / b * sin(a * 2.0 * PI * t + delta), sin(b * 2 * PI * t));
} 

[shader("compute")]
[numthreads(8, 8, 1)]
 void CSMain(uint3 DTid : SV_DispatchThreadID)
 {

     const uint width = cb[0].view.width;
     const uint height = cb[0].view.height;

	 if (DTid.x >= width || DTid.y >= height) {
		 return;
	 }

     // Transform the pixel's position from NDC to world space
     float2 worldPos = mul(float3(DTid.xy, 1.0f), cb[0].view.NDC2World());

     float minDist = 1e16;
     constexpr int N = 2048;
     for (int i = 0; i < N; ++i)
     {
         float t = float(i) / float(N);
         float2 curvePos = LissajousCurve(t);
         float dist = length(curvePos - worldPos);
         minDist = min(minDist, dist);
     }

      texture[DTid.xy] = 1.0 - min(smoothstep(0.0, 0.05, minDist), 1.0);

 }