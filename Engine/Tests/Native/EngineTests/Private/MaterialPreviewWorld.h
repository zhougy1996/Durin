#pragma once

#include "CoreMinimal.h"
#include "StaticMesh/DebugTriangle.h"
#include "Actors/StaticMeshActor.h"
#include "Components/StaticMeshComponent.h"
#include "DObject/StrongObjectPtr.h"
#include "Engine/World.h"
#include "Rendering/SceneInterface.h"
#include "StaticMesh/StaticMesh.h"
#include <gtest/gtest.h>

namespace Durin::Tests
{
	struct FMaterialPreviewWorld
	{
		TStrongObjectPtr<DWorld> World{NewObject<DWorld>()};
		DStaticMeshComponent* Surface = nullptr;

		void Initialize(IRendererModule& Renderer, DMaterialInterface* Material, double Depth = 0.5)
		{
			ASSERT_TRUE(World->InitWorld({.Renderer = &Renderer}));
			auto* Actor = World->SpawnActor<AStaticMeshActor>();
			ASSERT_TRUE(Actor);
			Surface = Actor->GetStaticMeshComponent();
			auto* Mesh = Durin::Testing::CreateDebugTriangle();
			ASSERT_TRUE(Mesh);
			Surface->SetStaticMesh(Mesh);
			Surface->SetWorldLocation({0, 0, Depth});
			ASSERT_TRUE(Surface->SetMaterial(Material));
			World->SendAllEndOfFrameUpdates();
		}

		~FMaterialPreviewWorld()
		{
			auto* Mesh = Surface ? Surface->GetStaticMesh() : nullptr;
			World->CleanupWorld();
			if (Mesh) Mesh->ReleaseResources();
		}
	};
}
