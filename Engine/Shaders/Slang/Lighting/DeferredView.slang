module DeferredView;

public struct FDeferredLightingUniform
{
    public uint DiagnosticMode;
    public uint AmbientOcclusionDebugMode;
    public uint StandardDeferredStart;
    public uint DirectionalShadowEnabled;
    public uint ContactVisibilityEnabled;
    public uint ContactVisibilityDebug;
    // Zero disables GTAO. Full and half resolution use one and two.
    public uint AmbientOcclusionDownsampleFactor;
    public uint CloudVisibilityEnabled;
};
