#pragma once

#include "CoreMinimal.h"

#include "AssetForge/Builtins/ImportedScene.h"
#include "StaticMesh/StaticMeshBuild.h"
#include "StaticMesh/StaticMeshImportSettings.h"
#include "StaticMesh/StaticMeshAttributes.h"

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

	inline auto MakeMeshDescription(
		const FImportedGeometry& Scene)
		-> FMeshDescription
	{
		FMeshDescription Result;
		FStaticMeshAttributes Attributes(Result);
		Result.PolygonGroups.reserve(Scene.MaterialSlots.size());
		for (const FImportedMaterialSlot& Slot : Scene.MaterialSlots)
		{
			Result.PolygonGroups.push_back({
				.Name = Slot.Name,
				.SourceMaterialIndex = Slot.SourceMaterialIndex,
				.SourceName = Slot.SourceName});
		}
		Result.Sections.reserve(Scene.Meshes.size());
		for (const FImportedMeshData& Mesh : Scene.Meshes)
		{
			FMeshDescriptionSection& Output = Result.Sections.emplace_back();
			Output.Name = Mesh.Name;
			Attributes.GetVertexPositions(Result.Sections.size() - 1).assign(Mesh.Positions.begin(), Mesh.Positions.end());
			Attributes.GetVertexInstanceNormals(Result.Sections.size() - 1).assign(Mesh.Normals.begin(), Mesh.Normals.end());
			Attributes.GetVertexInstanceTangents(Result.Sections.size() - 1).assign(Mesh.Tangents.begin(), Mesh.Tangents.end());
			for (uint32 Channel = 0;
				Channel < MaximumMeshDescriptionUVChannels;
				++Channel)
			{
				Attributes.GetVertexInstanceUVs(Result.Sections.size() - 1, Channel).assign(
					Mesh.UVChannels[Channel].begin(), Mesh.UVChannels[Channel].end());
			}
			Attributes.GetVertexInstanceColors(Result.Sections.size() - 1).assign(Mesh.Colors.begin(), Mesh.Colors.end());
			Output.Indices = Mesh.Indices;
			Output.SourceMaterialIndex = Mesh.SourceMaterialIndex;
		}
		return Result;
	}
}
