#pragma once

#include "CoreMinimal.h"

#include "Physics/PhysicsScene.h"

namespace Durin
{
	struct FPhysicsSceneQueryTestAccess
	{
		static auto GetMismatchCount(const FPhysicsScene& Scene) -> uint64
		{
			uint64 Result = 0;
			for (const FPhysicsSceneQueryCounters& Counters : Scene.Diagnostics.Queries)
				Result += Counters.CompareMismatches;
			return Result;
		}

		static constexpr auto GetBodyRecordSize() -> size_t { return sizeof(FPhysicsScene::FBodyRecord); }
		static constexpr auto GetSlotSize() -> size_t { return sizeof(FPhysicsScene::FSlot); }
		static constexpr auto GetSpatialNodeSize() -> size_t { return sizeof(FPhysicsScene::FSpatialNode); }

		static auto GetBodyBounds(const FPhysicsScene& Scene, FPhysicsActorHandle Handle)
			-> std::array<float, 6>
		{
			if (!Handle.IsValid() || Handle.Id > Scene.Slots.size()) return {};
			const FPhysicsScene::FSlot& Slot = Scene.Slots[static_cast<size_t>(Handle.Id - 1)];
			if (Slot.Generation != Handle.Generation || Slot.DenseOrNext >= Scene.Bodies.size()) return {};
			return Scene.Bodies[Slot.DenseOrNext].Bounds;
		}
	};
}
