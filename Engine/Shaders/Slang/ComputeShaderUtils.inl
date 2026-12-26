#define WRAPPED_GROUP_STRIDE 128u

#ifndef __cplusplus
uint GetUnWrappedDispatchGroupId(uint3 groupId)
{
    return groupId.x + (groupId.z * WRAPPED_GROUP_STRIDE + groupId.y) * WRAPPED_GROUP_STRIDE;
}
#undef WRAPPED_GROUP_STRIDE
#endif
