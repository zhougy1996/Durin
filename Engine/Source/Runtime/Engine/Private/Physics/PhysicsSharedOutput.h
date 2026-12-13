#pragma once

#include "CoreMinimal.h"
#if DURIN_WITH_EDITOR
#include "DerivedDataBuildOutput.h"
#include "Collision/CollisionGeometry.h"
#include "Physics/PhysicsCookHelper.h"

namespace Durin::PhysicsPrivate
{
	ENGINE_API auto WriteSharedOutput(DerivedData::FBuildOutputWriter Output, FCollisionCookedData Cooked,
		EBodySetupCollisionSourceMode Mode) -> std::string;
	struct FCookLayout
	{
		std::optional<FCollisionCookedData::FValidatedBlocks> Geometry;
		bool bSimple = false;
	};
	ENGINE_API auto PrepareSharedOutput(const DerivedData::FBuildOutput& Output,
		EBodySetupCollisionSourceMode Mode, FCookLayout& Layout) -> std::string;
	ENGINE_API auto AssembleSharedOutput(const FCookLayout& Layout, FPhysicsCookResult& Result) -> std::string;
}
#endif
