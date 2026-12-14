module DeferredView;

public struct FDeferredLightingUniform
{
    public uint DiagnosticMode;
    public uint AmbientOcclusionDebugMode;
    public uint StandardDeferredStart;
    // Zero disables GTAO. Full and half resolution use one and two.
    public uint AmbientOcclusionDownsampleFactor;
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
