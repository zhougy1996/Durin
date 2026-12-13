#pragma once

#include "CoreMinimal.h"
#if DURIN_WITH_EDITOR
#include "DerivedDataBuildOutput.h"
#include "Math/Box.h"
#include "StaticMesh/StaticMeshBuildTypes.h"
#include "StaticMesh/StaticMeshResources.h"

namespace Durin::StaticMeshPrivate
{
	ENGINE_API auto WriteSharedOutput(DerivedData::FBuildOutputWriter Output, std::unique_ptr<FStaticMeshRenderData> Product, uint32 MaterialSlotCount) -> std::string;
	struct FRenderLayout
	{
		struct FLOD;
		FBox LocalBounds;
		uint32 MaterialSlotCount = 0;
		std::vector<FLOD> LODs;

		ENGINE_API FRenderLayout();
		ENGINE_API ~FRenderLayout();
		ENGINE_API auto operator=(FRenderLayout&&) noexcept -> FRenderLayout&;
	};
	ENGINE_API auto PrepareSharedOutput(const DerivedData::FBuildOutput& Output, uint32 MaterialSlotCount,
		FRenderLayout& Layout) -> std::string;
	ENGINE_API auto AssembleSharedOutput(const FRenderLayout& Layout) -> std::unique_ptr<FStaticMeshRenderData>;
}
#endif
