module LightGridInjection;

RWByteAddressBuffer LightGrid;

bool CoversCell(uint bounds, uint index, uint3 cell)
{
    uint offset = bounds + index * 24;
    return all(cell >= LightGrid.Load3(offset)) && all(cell <= LightGrid.Load3(offset + 12));
}

[shader("compute")]
[numthreads(4,4,4)]
void InjectLights(uint3 cell : SV_DispatchThreadID)
{
    uint2 plane = LightGrid.Load2(8);
    uint3 shape = LightGrid.Load3(20); // depth slices, light count, index list offset
    if (any(cell >= uint3(plane, shape.x))) return;
    uint2 offsets = LightGrid.Load2(68); // cell headers, light bounds
    uint count = 0;
    for (uint i = 0; i < shape.y; ++i)
        if (CoversCell(offsets.y, i, cell)) ++count;
    uint start = 0;
    if (count != 0) LightGrid.InterlockedAdd(64, count, start);
    uint cellIndex = (cell.z * plane.y + cell.y) * plane.x + cell.x;
    LightGrid.Store2(offsets.x + cellIndex * 8, uint2(start, count));
    if (count == 0) return;
    uint dest = shape.z + start * 4;
    for (uint i = 0; i < shape.y; ++i)
    {
        if (CoversCell(offsets.y, i, cell))
        {
            LightGrid.Store(dest, i);
            dest += 4;
        }
    }
}
