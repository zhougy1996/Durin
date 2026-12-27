#pragma once

#include "CoreMinimal.h"
#include "MeshDescription/MeshDescription.h"

#include "AssetForge/Builtins/ImportedScene.h"

namespace Durin::AssetForge::Builtins
{
	// A mesh resource owns its primitives once, independently of node instances.
	struct FImportedMeshResource
	{
		std::string SourceName;
		std::vector<FMeshDescriptionSection> Primitives;
		// FBX binds local slot numbers to scene materials. Other formats use scene indices directly.
		std::vector<uint32> SlotMaterials;
		auto MaterialIndex(uint32 Slot, std::span<const uint32> InstanceMaterials = {}) const -> uint32
		{
			if (Slot < InstanceMaterials.size()) return InstanceMaterials[Slot];
			return SlotMaterials.empty() ? Slot : SlotMaterials[Slot];
		}
	};

	struct FImportedTransformNode
	{
		int32 ParentNodeIndex = -1;
		std::string SourceName;
		FMatrix4f LocalTransform{1.0f};
		FMatrix4f GlobalTransform{1.0f};
		// FBX nodes may reference several resources; glTF nodes reference at most one.
		std::vector<uint32> MeshIndices;
		std::vector<uint32> SlotMaterials;
	};

	struct FImportedSourceScene
	{
		std::string SourceName;
		std::vector<uint32> RootNodeIndices;
	};

	// Geometry is in the requested engine basis, with source numeric lengths and
	// origin retained. Transforms are conjugated by that basis, never baked into
	// resource vertices. Unit and pivot policy belongs to the output plan.
	struct FImportedDocument
	{
		std::vector<FImportedMeshResource> Meshes;
		std::vector<FImportedTransformNode> Nodes;
		std::vector<FImportedSourceScene> Scenes;
		uint32 DefaultSceneIndex = 0;
		std::vector<FImportedMaterial> Materials;
		std::vector<FImportedImage> Images;
		std::vector<FImportedDependency> Dependencies;
		std::vector<FSceneImportDiagnostic> Diagnostics;
		std::optional<double> MetersPerUnit;
	};

	// Empty SceneIndices selects the default scene. Shared nodes expand once.
	ASSETFORGEBUILTINS_API auto ExpandImportedDocument(const FImportedDocument& Document,
		std::span<const uint32> SceneIndices = {}, std::span<const uint32> MeshIndices = {})
		-> std::expected<FMeshDescription, std::string>;

	ASSETFORGEBUILTINS_API auto SelectImportedMeshResource(const FImportedDocument& Document, uint32 MeshIndex)
		-> std::expected<FMeshDescription, std::string>;

	ASSETFORGEBUILTINS_API auto ImportDocumentFromFile(std::string_view FilePath,
		FImportedDocument& OutDocument, const FMeshImportOptions& Options = {}) -> bool;
}
