module DeferredView;

public struct FDeferredDirectionalViewUniform
{
    public float4 ProjectionRow0;
    public float4 ProjectionRow1;
    public float4 ProjectionRow2;
    public float4 ProjectionRow3;
    public float4x4 ViewToWorld;
    public float4 ClearColor;
    // Encoding is paired with FDeferredDirectionalLightingRenderer::Render_RenderThread.
    // xy = inverse viewport; z = deferred debug mode when GTAO is enabled,
    // or -(mode + 1) when disabled; w = 1 to preserve background,
    // otherwise the negated AO debug mode.
    public float4 Params;
    // x = contact enabled, y = contact diagnostic, z = half-resolution AO,
    // w = cloud visibility enabled.
    public float4 ContactParams;
    public float DirectionalShadowEnabled;
    public uint FirstClusteredLight;
    public float2 ViewOrigin;
};

