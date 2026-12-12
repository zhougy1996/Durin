    float2 zoneXY = arg0;
    float steepness = arg1;
    float time = arg2;
    uint waterBodyIndex = uint(max(arg3, 0.0));
    if (waterBodyIndex == 0 || waterBodyIndex > uint(WaterData[0].x)) return float4(0, 0, 1, 0);
    uint2 body = uint2(WaterData[waterBodyIndex].xy);
    uint count = min(body.y, 16u);
    if (count == 0) return float4(0, 0, 1, 0);
    float4 waves[16];

    // Cache the time-dependent phase once, outside the inverse solve.
    float2 direction[16];
    float3 phase[16];
    for (uint i = 0; i < count; ++i)
    {
        float4 w = WaterData[body.x + i];
        waves[i] = w;
        direction[i] = float2(cos(w.x), sin(w.x));
        float2 k = w.z * direction[i];
        float travel = fmod(sqrt(9.81 * w.z) * time, 6.28318530718);
        phase[i] = float3(k, dot(k, zoneXY) + w.w - travel);
    }

    // Invert horizontal displacement at fixed XY to keep shared shorelines aligned.
    float2 correction = float2(0, 0);
    [loop]
    for (int iteration = 0; iteration < 4; ++iteration)
    {
        float2 nextOffset = float2(0, 0);
        for (uint i = 0; i < count; ++i)
        {
            float angle = dot(phase[i], float3(correction, 1));
            nextOffset -= steepness * waves[i].y * direction[i] * cos(angle);
        }
        correction = nextOffset;
    }

    float height = 0;
    float3 tangentX = float3(1, 0, 0);
    float3 tangentY = float3(0, 1, 0);
    for (uint i = 0; i < count; ++i)
    {
        float angle = dot(phase[i], float3(correction, 1));
        float amplitude = waves[i].y;
        float ak = amplitude * waves[i].z;
        float2 d = direction[i];
        height += amplitude * sin(angle);
        float3 derivative = float3(-steepness * ak * sin(angle) * d, ak * cos(angle));
        tangentX += derivative * d.x;
        tangentY += derivative * d.y;
    }
    // Preserve the unnormalized normal for the river-mouth slope calculation.
    return float4(cross(tangentX, tangentY), height);
