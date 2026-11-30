#pragma once

#include "Actors/StaticMeshActor.h"
#include "Asset/Load.h"
#include "Asset/AssetCompilingManager.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/World.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "StaticMesh/StaticMesh.h"
#include <gtest/gtest.h>

namespace Durin::Testing
{
    struct FSkyMeshFixture
    {
        AStaticMeshActor* Actor{};
        DMaterialInstanceDynamic* Material{};

        auto Initialize(DWorld& World) -> bool
        {
            FSoftObjectPath MeshPath, MaterialPath;
            if (!FSoftObjectPath::TryCreate("/Engine/Models/Sphere.Sphere", MeshPath)
                || !FSoftObjectPath::TryCreate("/Engine/Materials/DefaultProceduralSky.DefaultProceduralSky", MaterialPath)) return false;
            auto* Mesh = LoadObject<DStaticMesh>(MeshPath);
            auto* Parent = LoadObject<DMaterial>(MaterialPath);
            if (!Mesh || !Parent) return false;
            FAssetCompilingManager::Get().FinishCompilationForObject(*Mesh);
            Parent->CacheResourceShadersForRendering(EMaterialShaderPrecompileMode::Synchronous);
            Material = DMaterialInstanceDynamic::Create(Parent);
            Actor = World.SpawnActor<AStaticMeshActor>("SkyDome");
            if (!Material || !Actor) return false;
            auto* Component = Actor->GetStaticMeshComponent();
            Component->SetStaticMesh(Mesh);
            return Component->SetMaterial(Material);
        }

        void SetColor(const char* Name, FVector3f Value)
        {
            ASSERT_TRUE(Material->SetParameterValueByInfo({.Name = FName(Name)},
                FMaterialParameterValue::MakeVector4(FVector4(Value, 1))));
        }

        void SetRadianceColors(FVector3f Zenith, FVector3f Horizon, FVector3f Ground, FVector3f Halo)
        {
            SetColor("Zenith", Zenith);
            SetColor("Horizon", Horizon);
            SetColor("Ground", Ground);
            SetColor("Halo", Halo);
        }
    };
}
