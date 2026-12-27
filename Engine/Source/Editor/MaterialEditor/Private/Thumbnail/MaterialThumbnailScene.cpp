#include "Thumbnail/MaterialThumbnailScene.h"
#include "Thumbnail/ThumbnailDrawContext.h"
#include "Thumbnail/ThumbnailMaterialReadiness.h"
#include "DObject/WeakObjectPtr.h"
#include "Engine/StreamableManager.h"

#include "Asset/Asset.h"
#include "Components/StaticMeshComponent.h"
#include "Engine/Actor.h"
#include "Engine/World.h"
#include "Materials/Material.h"
#include "Math/Operations.h"
#include "StaticMesh/StaticMesh.h"
#include "StaticMesh/StaticMeshCompilation.h"

namespace Durin::MaterialEditor
{
	namespace
	{
		auto StudioLight(double PitchDegrees, double YawDegrees, float Intensity, int32 Priority = 0)
			-> FThumbnailDirectionalLight
		{
			const double Pitch = Math::DegreesToRadians(PitchDegrees);
			const double Yaw = Math::DegreesToRadians(YawDegrees);
			return {{std::cos(Pitch) * std::cos(Yaw), std::cos(Pitch) * std::sin(Yaw), std::sin(Pitch)},
				Intensity, Priority};
		}

		// UE 5.8 thumbnail studio angles and intensities. The strongest light wins forward shading.
		const FThumbnailVisualContract MaterialStudio{
			.DirectionalLights = {
				StudioLight(304.736, 39.84, 0.2f),
				StudioLight(-40.0, -144.678, 5.0f, 2),
				StudioLight(299.235, 144.993, 1.0f)},
			.SkyLightIntensity = 1.69f,
			.SphereUniformScale = 1.65f};

		void BindPreviewMaterial(DStaticMeshComponent& Component, DMaterialInterface* Material)
		{
			for (uint32 Slot = 0; Slot < Component.GetNumMaterials(); ++Slot)
				Component.SetMaterial(Slot, Material);
		}

		auto MakeMaterialPreviewView(double Radius, const FAssetThumbnailOutputSettings& Output) -> FThumbnailPreviewView
		{
			const auto& Contract = MaterialStudio;
			// Fit the tangent silhouette of the centered sphere along the shorter image axis.
			constexpr double DiameterFraction = 0.90;
			const double Aspect = static_cast<double>(Output.Width) / Output.Height;
			const double HalfFov = Math::DegreesToRadians(Contract.VerticalFieldOfViewDegrees * 0.5);
			const double HalfAngle = std::atan(std::tan(HalfFov) * std::min(1.0, Aspect) * DiameterFraction);
			const double Distance = Radius / std::sin(HalfAngle);
			const FVector3 Eye = Math::Normalize(FVector3(
				Contract.CameraDirectionX,
				Contract.CameraDirectionY,
				Contract.CameraDirectionZ)) * Distance;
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

	FMaterialThumbnailScene::FMaterialThumbnailScene()
		: FThumbnailPreviewScene(MaterialStudio)
	{
	}

	FMaterialThumbnailScene::~FMaterialThumbnailScene()
	{
		if (SphereLoad) SphereLoad->CancelHandle();
	}

	auto FMaterialThumbnailScene::Prepare(DMaterialInterface& Material, FThumbnailDrawContext& Context) -> std::expected<bool, std::string>
	{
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
		auto Resource = QueryMaterialThumbnailReadiness(Material);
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
		const auto PreparedSphereResourceRevision = Sphere->GetRenderResourceStatus().Revision;
		if (!IsAvailable()) return std::unexpected(GetDiagnostic());
		auto* Actor = GetPreviewActor();
		auto* Component = Actor ? Actor->FindComponentByExactClass<DStaticMeshComponent>() : nullptr;
		if (Actor && !Component)
			Component = Cast<DStaticMeshComponent>(Actor->AddInstanceComponent(
				DStaticMeshComponent::StaticClass(), "MaterialPreview"));
		if (!Component) return std::unexpected("The rendered-thumbnail material preview is unavailable.");
		Component->SetStaticMesh(Sphere);
		FTransform Transform;
		Transform.Scale3D = FVector3(MaterialStudio.SphereUniformScale);
		Component->SetWorldTransform(Transform);
		BindPreviewMaterial(*Component, &Material);
		auto Prepared = PreparePrimitive(*Component, Context);
		Component->ClearMaterialOverrides();
		if (!Prepared || !*Prepared) return Prepared;
		Context.SetValidation([Material = TWeakObjectPtr<DMaterialInterface>(&Material),
			Sphere = TWeakObjectPtr<DStaticMesh>(Sphere), PreparedMaterialSnapshot = std::move(**Resource),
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

	auto FMaterialThumbnailScene::Draw(DMaterialInterface& Material, FThumbnailDrawContext& Context) -> void
	{
		auto* Actor = GetPreviewActor();
		auto* Component = Actor ? Actor->FindComponentByExactClass<DStaticMeshComponent>() : nullptr;
		if (!Component || !Component->GetStaticMesh()) return Context.Fail("The rendered-thumbnail material preview is unavailable.");
		const auto Bounds = Component->GetStaticMesh()->GetLOD0LocalBounds();
		if (!Bounds) return Context.Fail("The thumbnail sphere bounds are unavailable.");
		const auto Extent = Bounds->GetExtent();
		const double Radius = std::max({Extent.x, Extent.y, Extent.z}) * MaterialStudio.SphereUniformScale;
		if (!std::isfinite(Radius) || Radius <= 0) return Context.Fail("The thumbnail sphere radius is invalid.");
		BindPreviewMaterial(*Component, &Material);
		Context.SubmitViewFamily(*this, MakeMaterialPreviewView(Radius, Context.GetOutputSettings()));
		Component->ClearMaterialOverrides();
	}

} // namespace Durin::MaterialEditor
