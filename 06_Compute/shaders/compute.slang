RWTexture2D<float> texture : register(u0);

[shader("compute")]
[numthreads(8, 8, 1)]
 void CSMain(uint3 DTid : SV_DispatchThreadID)
 {
     uint width, height;
     texture.GetDimensions(width, height);

	 if (DTid.x >= width || DTid.y >= height) {
		 return;
	 }

	 texture[DTid.xy] = float(DTid.y) / float(height);
 }