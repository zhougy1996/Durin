#include "Thumbnail/ThumbnailRenderer.h"
#include "Thumbnail/ThumbnailDrawContext.h"
#include "Thumbnail/ThumbnailPreviewScene.h"
#include "Thumbnail/MaterialThumbnailRenderer.h"
#include "Thumbnail/ThumbnailMaterialReadiness.h"
#include "DObject/WeakObjectPtr.h"
#include "Engine/StreamableManager.h"

#include "Asset/Asset.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Actor.h"
#include "Engine/World.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Math/Operations.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshCompilation.h"

namespace Durin::MaterialEditor
{
	namespace
	{
		constexpr float MaterialThumbnailSphereScale = 1.65f;

		void BindPreviewMaterial(DStaticMeshComponent& Component, DMaterialInterface* Material)
		{
			for (uint32 Slot = 0; Slot < Component.GetNumMaterials(); ++Slot)
				Component.SetMaterial(Slot, Material);
		}

		auto MakeMaterialPreviewView() -> FThumbnailPreviewView
		{
			const FThumbnailVisualContract Contract;
			const FVector3 Eye = Math::Normalize(FVector3(
				Contract.CameraDirectionX,
				Contract.CameraDirectionY,
				Contract.CameraDirectionZ)) * static_cast<double>(Contract.CameraDistance);
			const FVector3 Forward = Math::Normalize(-Eye);
			const FVector3 Right = Math::Normalize(
				Math::Cross(FVectorConstants::Up, Forward));
			const FVector3 Up = Math::Normalize(Math::Cross(Forward, Right));
			return {
				.CameraPosition = {Eye.x, Eye.y, Eye.z},
				.CameraForward = {Forward.x, Forward.y, Forward.z},
				.CameraRight = {Right.x, Right.y, Right.z},
				.CameraUp = {Up.x, Up.y, Up.z},
				.VerticalFieldOfViewDegrees = Contract.VerticalFieldOfViewDegrees,
				.NearClipDistance = Contract.NearClipDistance,
				.FarClipDistance = Contract.FarClipDistance,
				.ClearRed = 0.0f,
				.ClearGreen = 0.0f,
				.ClearBlue = 0.0f,
				.ClearAlpha = 0.0f};
		}

	} // namespace

	DMaterialThumbnailRenderer::DMaterialThumbnailRenderer(
		const FObjectInitializer& Initializer)
		: Super(Initializer)
	{
	}

	auto DMaterialThumbnailRenderer::BeginDestroy() -> void
	{
		if (SphereLoad) SphereLoad->CancelHandle();
		SphereLoad.reset();
		Super::BeginDestroy();
	}

	auto DMaterialThumbnailRenderer::CanVisualizeAsset(DObject* Object) const -> bool
	{
		return Cast<DMaterialInterface>(Object) != nullptr;
	}

	auto DMaterialThumbnailRenderer::PrepareDraw(DObject* Object, FThumbnailDrawContext& Context) -> std::expected<bool, std::string>
	{
		auto* Material = Cast<DMaterialInterface>(Object);
		if (!Material) return std::unexpected("The renderer cannot visualize this asset.");
		if (auto* Instance = Cast<DMaterialInstance>(Material); Instance && !Instance->GetParent())
			return std::unexpected("The material instance has no valid parent.");
		if (!SphereLoad)
		{
			FSoftObjectPath Path;
			if (!FSoftObjectPath::TryCreate(FThumbnailVisualContract::SphereAssetPath, Path))
				return std::unexpected("The thumbnail sphere path is invalid.");
			SphereLoad = GetStreamableManager().RequestAsyncLoad(Path, {}, DStaticMesh::StaticClass());
		}
		if (!SphereLoad) return std::unexpected("The thumbnail sphere load is unavailable.");
		if (!SphereLoad->IsComplete()) return false;
		if (const auto& Failure = SphereLoad->GetError())
		{
			auto Error = Failure->ToString();
			SphereLoad.reset();
			return std::unexpected(std::move(Error));
		}
		auto* Sphere = Cast<DStaticMesh>(SphereLoad->GetLoadedAsset());
		if (!Sphere) return std::unexpected("The thumbnail sphere mesh is unavailable.");
		auto Resource = QueryMaterialThumbnailReadiness(*Material);
		if (!Resource) return std::unexpected(Resource.error());
		if (!Resource->has_value()) return false;
		// PostLoad schedules mesh compilation; asset residency does not imply render data is ready.
		if (Sphere->IsCompiling())
			return false;
		FStaticMeshRenderResourceStatus SphereStatus =
			Sphere->GetRenderResourceStatus();
		if (SphereStatus.Readiness == EStaticMeshRenderResourceReadiness::Unavailable)
		{
			Sphere->RequestRenderDataAndResources();
			if (Sphere->GetRenderDataLoadError().Code != ECookedMeshLoadError::None)
				return std::unexpected("The thumbnail sphere render data could not be loaded.");
			if (!Sphere->GetRenderData())
				return false;
			SphereStatus = Sphere->GetRenderResourceStatus();
		}
		if (SphereStatus.Readiness == EStaticMeshRenderResourceReadiness::InvalidData
			|| SphereStatus.Readiness == EStaticMeshRenderResourceReadiness::Unavailable)
			return std::unexpected("The rendered-thumbnail sphere render resource is unavailable.");
		const bool bSphereReady = SphereStatus.Readiness
			== EStaticMeshRenderResourceReadiness::Ready;
		if (!bSphereReady) return false;
		const auto PreparedMaterialSnapshot = **Resource;
		const auto PreparedSphereResourceRevision = Sphere->GetRenderResourceStatus().Revision;
		auto& Scene = GetPreviewScene();
		if (!Scene.IsAvailable()) return std::unexpected(Scene.GetDiagnostic());
		auto* Actor = Scene.GetPreviewActor();
		auto* Component = Actor ? Actor->FindComponentByExactClass<DStaticMeshComponent>() : nullptr;
		if (Actor && !Component)
			Component = Cast<DStaticMeshComponent>(Actor->AddInstanceComponent(
				DStaticMeshComponent::StaticClass(), "MaterialPreview"));
		if (!Component) return std::unexpected("The rendered-thumbnail material preview is unavailable.");
		Component->SetStaticMesh(Sphere);
		FTransform Transform;
		Transform.Scale3D = FVector3(MaterialThumbnailSphereScale);
		Component->SetWorldTransform(Transform);
		BindPreviewMaterial(*Component, Material);
		auto Prepared = Scene.PreparePrimitive(*Component, Context);
		Component->ClearMaterialOverrides();
		if (!Prepared || !*Prepared) return Prepared;
		Context.SetValidation([Material = TWeakObjectPtr<DMaterialInterface>(Material),
			Sphere = TWeakObjectPtr<DStaticMesh>(Sphere), PreparedMaterialSnapshot,
			PreparedSphereResourceRevision] {
			if (!Material.IsValid() || !Sphere.IsValid()) return false;
			auto Current = QueryMaterialThumbnailReadiness(*Material.Get());
			const auto MeshStatus = Sphere.Get()->GetRenderResourceStatus();
			return Current && *Current == PreparedMaterialSnapshot
				&& MeshStatus.Readiness == EStaticMeshRenderResourceReadiness::Ready
				&& MeshStatus.Revision == PreparedSphereResourceRevision;
		});
		return true;
	}

	auto DMaterialThumbnailRenderer::Draw(DObject* Object, FThumbnailDrawContext& Context) -> void
	{
		auto* Material = Cast<DMaterialInterface>(Object);
		auto& Scene = GetPreviewScene();
		auto* Actor = Scene.GetPreviewActor();
		auto* Component = Actor ? Actor->FindComponentByExactClass<DStaticMeshComponent>() : nullptr;
		if (!Component) return Context.Fail("The rendered-thumbnail material preview is unavailable.");
		BindPreviewMaterial(*Component, Material);
		Context.SubmitViewFamily(Scene, MakeMaterialPreviewView());
		Component->ClearMaterialOverrides();
	}

} // namespace Durin::MaterialEditor
