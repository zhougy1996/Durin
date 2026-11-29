#pragma once

#include "WorldPartition/WorldPartitionCook.h"
#include "RoadNet/RoadNetActor.h"

namespace Durin::RoadNet
{
	auto PrepareRoadSurface(const ARoadNetActor& Host, DStaticMesh& Mesh) -> FWorldPartitionFragmentSource;
}
