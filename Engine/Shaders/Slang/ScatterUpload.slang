module ScatterUpload;

#include "ComputeShaderUtils.inl"

StructuredBuffer<uint> ScatterIndices;
StructuredBuffer<uint4> ScatterData;
RWStructuredBuffer<uint4> ScatterDestination;

[shader("compute")]
[numthreads(64, 1, 1)]
void ScatterMain(uint3 groupId : SV_GroupID, uint lane : SV_GroupIndex)
{
    const uint word = GetUnWrappedDispatchGroupId(groupId) * 64 + lane;
    if (word >= ScatterIndices[0]) return;
    const uint wordsPerRecord = ScatterIndices[1];
    const uint target = ScatterIndices[2 + word / wordsPerRecord];
    ScatterDestination[target * wordsPerRecord + word % wordsPerRecord] = ScatterData[word];
}
