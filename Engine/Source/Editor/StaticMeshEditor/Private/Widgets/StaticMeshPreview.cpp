#include "Widgets/StaticMeshPreview.h"

#include "Components/StaticMeshComponent.h"
#include "Engine/Actor.h"
#include "Preview/AssetPreviewHost.h"
#include "Preview/OrbitAssetPreview.h"
#include "StaticMesh/StaticMesh.h"

namespace Durin::StaticMeshEditor
{
	class FStaticMeshPreview::FImpl
	{
	public:
		explicit FImpl(uint64 PreviewId)
		{
			auto Client = std::make_unique<FOrbitAssetPreviewViewportClient>();
			ViewportClient = Client.get();
			Host = std::make_unique<FAssetPreviewHost>(
				FAssetPreviewHostConfig{
					.SceneName = FName(std::format("StaticMeshPreview_{}", PreviewId)),
					.ContentActorName = FName(std::format("StaticMeshPreviewActor_{}", PreviewId)),
					.LightActorName = FName(std::format("StaticMeshPreviewLightActor_{}", PreviewId))},
				std::move(Client));
			if (!Host->IsAvailable())
			{
				Error = Host->GetDiagnostic();
				return;
			}

			PreviewMesh = Host->GetContentActor()
				? Cast<DStaticMeshComponent>(Host->GetContentActor()->AddInstanceComponent(
					DStaticMeshComponent::StaticClass(), "PreviewMesh"))
				: nullptr;
			if (PreviewMesh == nullptr)
			{
				Error = "The StaticMesh preview component could not be created.";
				return;
			}
		}

		~FImpl()
		{
			if (PreviewMesh != nullptr) PreviewMesh->SetStaticMesh(nullptr);
		}

		auto SetVisible(bool bVisible) -> void
		{
			if (Host) Host->SetVisible(bVisible);
		}

		auto SetWireframe(bool bWireframe) -> void
		{
			if (ViewportClient == nullptr) return;
			ViewportClient->SetWireframe(bWireframe);
		}

		auto IsWireframe() const -> bool
		{
			return ViewportClient != nullptr && ViewportClient->IsWireframe();
		}

		auto ResetView() -> void
		{
			if (ViewportClient != nullptr) ViewportClient->GetController().Reset();
		}

		auto GetViewportWidget() -> std::shared_ptr<MWidget>
		{
			return Host->GetViewportWidget([Client = ViewportClient](const FAssetPreviewViewportInput& Input) {
				Client->GetController().ApplyInput(Input);
			});
		}

		auto Update(DStaticMesh& Mesh) -> std::string
		{
			if (!Error.empty()) return Error;
			(void)Mesh.RequestRenderDataAndResources();
			const auto Status = Mesh.GetRenderResourceStatus();
			auto Unavailable = [this](const char* Reason) {
				if (CurrentMesh) PreviewMesh->SetStaticMesh(nullptr);
				CurrentMesh = nullptr;
				SetVisible(false);
				return Reason;
			};
			if (!Status.IsReady())
			{
				if (Status.Readiness == EStaticMeshRenderResourceReadiness::Queued) return Unavailable("Loading render resources...");
				if (Status.Readiness == EStaticMeshRenderResourceReadiness::InvalidData) return Unavailable("Invalid CPU geometry");
				return Unavailable("Render data unavailable");
			}
			if (CurrentMesh != &Mesh || CurrentRevision != Status.Revision)
			{
				const auto Bounds = Mesh.GetLOD0LocalBounds();
				if (!Bounds || !ViewportClient->GetController().FrameBounds(*Bounds))
					return Unavailable("Invalid mesh bounds");
				PreviewMesh->SetStaticMesh(&Mesh);
				CurrentMesh = &Mesh;
				CurrentRevision = Status.Revision;
			}
			SetVisible(true);
			return {};
		}

	private:
		std::unique_ptr<FAssetPreviewHost> Host;
		FOrbitAssetPreviewViewportClient* ViewportClient = nullptr;
		TObjectPtr<DStaticMeshComponent> PreviewMesh;
		DStaticMesh* CurrentMesh = nullptr;
		uint64 CurrentRevision = 0;
		std::string Error;
	};

	FStaticMeshPreview::FStaticMeshPreview(uint64 PreviewId)
		: Impl(std::make_unique<FImpl>(PreviewId))
	{
	}

	FStaticMeshPreview::~FStaticMeshPreview() = default;
	auto FStaticMeshPreview::SetVisible(bool bVisible) -> void { Impl->SetVisible(bVisible); }
	auto FStaticMeshPreview::GetViewportWidget() -> std::shared_ptr<MWidget> { return Impl->GetViewportWidget(); }
	auto FStaticMeshPreview::Update(DStaticMesh& Mesh) -> std::string { return Impl->Update(Mesh); }
	auto FStaticMeshPreview::ResetView() -> void { Impl->ResetView(); }
	auto FStaticMeshPreview::SetWireframe(bool bWireframe) -> void { Impl->SetWireframe(bWireframe); }
	auto FStaticMeshPreview::IsWireframe() const -> bool { return Impl->IsWireframe(); }
}
