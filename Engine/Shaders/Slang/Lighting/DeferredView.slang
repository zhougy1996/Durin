module DeferredView;

public struct FDeferredLightingUniform
{
    public uint StandardDeferredStart;
    public uint AmbientOcclusionEnabled;
};

public struct FDirectionalLightUniform
{
    public float4 Direction;
    public float4 ColorIntensity;
    public uint DirectionalShadowEnabled;
    public uint ContactVisibilityEnabled;
    public float CloudShadowStrength;
    public uint ContactVisibilityDebug;
    public float4 CloudAxisU;
    public float4 CloudAxisV;
    public float4 CloudLayer;
};
