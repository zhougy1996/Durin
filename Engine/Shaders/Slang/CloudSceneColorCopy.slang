module CloudSceneColorCopy;

Texture2D<float4> SceneColorTexture;

[shader("fragment")]
float4 FragmentMain(float4 position : SV_Position) : SV_Target0
{
	return SceneColorTexture.Load(int3(int2(position.xy), 0));
}
