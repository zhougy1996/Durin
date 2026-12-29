#pragma once

#include "CoreMinimal.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshBuild.h"
#include "StaticMesh/StaticMeshResources.h"
#include "DObject/Package.h"
#include "../StaticMeshTestAccess.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "StaticMesh/StaticMeshData.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
	inline auto CreateDebugTriangle(DObject* Outer = nullptr,
		std::initializer_list<const char*> ExtraSlots = {}) -> DStaticMesh*
	{
		DStaticMesh* Mesh = NewObject<DStaticMesh>(Outer ? Outer : GetTransientPackage());
		std::vector<FMeshMaterialSlotDefinition> Slots{{.Name = FName("Default")}};
		auto RenderData = std::make_unique<FStaticMeshRenderData>();
		RenderData->MaterialSlots.push_back({"Default", 0});
		for (const char* Name : ExtraSlots)
		{
			const auto Index = static_cast<uint32>(Slots.size());
			Slots.push_back({.Name = FName(Name), .SourceName = Name, .SourceMaterialIndex = Index});
			RenderData->MaterialSlots.push_back({Name, Index});
		}
		FStaticMeshTestAccess::SetMaterialSlots(Mesh, std::move(Slots));
		FStaticMeshLODResources& LOD = RenderData->LODResources.emplace_back();
		LOD.ScreenSize = GenerateDefaultStaticMeshLODScreenSizes(1).front();
		LOD.VertexBuffers.PositionVertexBuffer.Init({
			FVector3f(-0.65f, -0.45f, 0.0f),
			FVector3f(0.65f, -0.45f, 0.0f),
			FVector3f(0.0f, 0.65f, 0.0f)
		});
		LOD.IndexBuffer.Init({0, 1, 2});
		LOD.VertexBuffers.StaticMeshVertexBuffer.TangentsVertexBuffer.Init(
			std::vector<FVector3f>(
				3, FVector3f(0.0f, 0.0f, 1.0f)),
			std::vector<FVector4f>(
				3, FVector4f(1.0f, 0.0f, 0.0f, 1.0f)));
		LOD.VertexBuffers.StaticMeshVertexBuffer.TexCoordVertexBuffer.Init(
			{}, 3, 0);
		LOD.VertexBuffers.ColorVertexBuffer.Init({}, 3);
		LOD.VertexBuffers.Finalize(
			LOD.NumTexCoords, LOD.bHasColorVertexData);
		LOD.Sections.push_back({"Default", 0, 3, 0, 2, 0, {}});
		RenderData->RecalculateBounds();
		if (auto Result = PublishStaticMeshRenderData(*Mesh, std::move(RenderData)); !Result)
		{
			ADD_FAILURE() << Result.error();
			MarkAsGarbage(Mesh);
			return nullptr;
		}
		return Mesh;
	}
}
