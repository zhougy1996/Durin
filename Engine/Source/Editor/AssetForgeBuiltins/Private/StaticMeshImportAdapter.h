#pragma once

#include "CoreMinimal.h"

#include "AssetForge/Builtins/ImportedScene.h"
#include "StaticMesh/StaticMeshImportSettings.h"

namespace Durin::AssetForge::Builtins
{
	inline auto ImportAxisVector(EStaticMeshImportAxis Axis) -> FVector3f
	{
		switch (Axis)
		{
		case EStaticMeshImportAxis::PositiveX: return {1.0f, 0.0f, 0.0f};
		case EStaticMeshImportAxis::NegativeX: return {-1.0f, 0.0f, 0.0f};
		case EStaticMeshImportAxis::PositiveY: return {0.0f, 1.0f, 0.0f};
		case EStaticMeshImportAxis::NegativeY: return {0.0f, -1.0f, 0.0f};
		case EStaticMeshImportAxis::PositiveZ: return {0.0f, 0.0f, 1.0f};
		case EStaticMeshImportAxis::NegativeZ: return {0.0f, 0.0f, -1.0f};
		}
		return {};
	}

	inline auto MakeMeshImportOptions(
		const FStaticMeshImportSettings& Settings,
		std::string RootSourcePath = {}) -> FMeshImportOptions
	{
		const FVector3f Forward = ImportAxisVector(Settings.ForwardAxis);
		const FVector3f Right = ImportAxisVector(Settings.RightAxis);
		const FVector3f Up = ImportAxisVector(Settings.UpAxis);
		FMeshImportOptions Options;
		for (uint32 Component = 0; Component < 3; ++Component)
		{
			Options.SourceToEngine[Component][0] = Forward[Component];
			Options.SourceToEngine[Component][1] = Right[Component];
			Options.SourceToEngine[Component][2] = Up[Component];
		}
		Options.RootSourcePath = std::move(RootSourcePath);
		return Options;
	}
}
