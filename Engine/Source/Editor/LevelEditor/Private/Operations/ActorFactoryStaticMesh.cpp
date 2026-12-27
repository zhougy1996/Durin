#include "Operations/ActorFactoryStaticMesh.h"
#include "Actors/StaticMeshActor.h"
#include "Components/StaticMeshComponent.h"
#include "Factories/ActorFactory.h"
#include "StaticMesh/StaticMesh.h"
#include "Materials/MaterialInterface.h"

namespace Durin::LevelEditor
{
	namespace
	{
		class FActorFactoryStaticMesh final : public FActorFactory
		{
		public:
			FActorFactoryStaticMesh() : FActorFactory(DStaticMesh::StaticClass(), AStaticMeshActor::StaticClass()) {}
			auto PlaceAsset(DEditorActorSubsystem& Editor, const FAssetPlacementInfo& Info,
				DObject& Asset, std::string* OutError) const -> std::vector<TWeakObjectPtr<AActor>> override
			{
				const auto* Mesh = Cast<DStaticMesh>(&Asset);
				for (const auto& Override : Info.MaterialOverrides)
					if (!Mesh || Override.Slot >= Mesh->GetNumMaterialSlots() || !Override.Material.Get())
					{
						if (OutError) *OutError = "Invalid static mesh material binding.";
						return {};
					}
				return FActorFactory::PlaceAsset(Editor, Info, Asset, OutError);
			}
		private:
			auto ConfigureActor(DObject& Asset, AActor& Actor, const FAssetPlacementInfo& Info) const -> void override
			{
				auto* Component = static_cast<AStaticMeshActor&>(Actor).GetStaticMeshComponent();
				Component->SetStaticMesh(static_cast<DStaticMesh*>(&Asset));
				for (const auto& Override : Info.MaterialOverrides)
					Component->SetMaterial(Override.Slot, Override.Material.Get());
			}
		};

	}

	auto RegisterStaticMeshActorFactory() -> FModularFeatureRegistration
	{
		static FActorFactoryStaticMesh Mesh;
		return RegisterModularFeature(Mesh);
	}
}
