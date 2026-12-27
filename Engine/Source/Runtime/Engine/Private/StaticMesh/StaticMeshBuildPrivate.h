#pragma once

#include "CoreMinimal.h"
#include "StaticMesh/StaticMeshBuild.h"
#if DURIN_WITH_EDITORONLY_DATA
namespace Durin::StaticMeshPrivate
{
	auto FitsRenderSource(const FStaticMeshSource& Source, size_t SlotCount, uint64 Budget) -> bool;
}
#endif

#if DURIN_WITH_EDITOR && DURIN_WITH_EDITORONLY_DATA
#include "Asset/PreparedBuild.h"
#include "DerivedDataBuildFunction.h"

namespace Durin::StaticMeshPrivate
{
	ENGINE_API auto MakeRenderBuildFunction() -> std::shared_ptr<const DerivedData::IBuildFunction>;
	ENGINE_API auto MakeRenderInputResolver(const FStaticMeshBuildRequest& Request) -> std::shared_ptr<const DerivedData::IBuildInputResolver>;

	auto ShutdownBuildSessions() -> void;
	using FRenderBuildResult = std::expected<std::unique_ptr<FStaticMeshRenderData>, std::string>;
	// Detached inputs only; cancellation is owned across cache callbacks.
	struct FRenderLayout;
	using FRenderBuildCompletion = AssetPrivate::TPreparedBuild<FRenderLayout>;
	auto DispatchRenderBuild(FStaticMeshBuildRequest& Request, std::optional<uint64> BuilderVersion,
		DerivedData::IRequestOwner& Owner, uint64 MaximumWorkingSetBytes,
		FRenderBuildCompletion::FCallback Completion) -> void;
	// CPU consumption runs on a worker after the build callback has retired.
	auto ConsumeRenderBuild(const FStaticMeshBuildSettings& Settings, FRenderBuildCompletion Completion,
		uint64 MaximumWorkingSetBytes) -> FRenderBuildResult;
}
#endif
