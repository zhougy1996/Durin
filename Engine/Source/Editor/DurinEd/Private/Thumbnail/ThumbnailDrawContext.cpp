#include "Thumbnail/ThumbnailDrawContext.h"
#include "Thumbnail/ThumbnailRenderer.h"
#include "DObject/Object.h"
#include "Thumbnail/ThumbnailRenderTarget.h"
#include "Components/PrimitiveComponent.h"
#include "Thumbnail/ThumbnailPreviewScene.h"
#include "DObject/WeakObjectPtr.h"
#include "DObject/Package.h"

namespace Durin
{
	struct FThumbnailDrawContext::FImpl
	{
		TWeakObjectPtr<DObject> Object;
		FThumbnailRenderTarget* DrawOutput = nullptr;
		std::vector<FMaterialPSOPrecacheRequestID> ComponentPSOs;
		std::function<bool()> Validator;
	};
	FThumbnailDrawContext::FThumbnailDrawContext(DObject* Object) : Impl(std::make_unique<FImpl>())
	{
		Impl->Object = Object;
	}
	FThumbnailDrawContext::~FThumbnailDrawContext() = default;
	auto FThumbnailDrawContext::DrawPrepared(DThumbnailRenderer& Renderer, DObject* Object, FThumbnailRenderTarget& Output) -> void
	{
		Result = {};
		Impl->DrawOutput = &Output;
		Status = EState::Drawing;
		Renderer.Draw(Object, *this);
		Impl->DrawOutput = nullptr;
		if (Status == EState::Drawing) Fail("Thumbnail draw returned without submitting an output.");
	}
	auto FThumbnailDrawContext::Fail(std::string Diagnostic) -> void
	{
		Status = EState::Failed;
		this->Diagnostic = Diagnostic.empty() ? "Thumbnail drawing failed." : std::move(Diagnostic);
	}
	auto FThumbnailDrawContext::SetValidation(std::function<bool()> Validator) -> void { Impl->Validator = std::move(Validator); }
	auto FThumbnailDrawContext::Validate() const -> std::expected<void, std::string>
	{
		const auto* Object = Impl->Object.Get();
		if (Status != EState::Ready || !Object)
			return std::unexpected("The thumbnail draw is not ready.");
		if (Impl->Validator && !Impl->Validator())
			return std::unexpected("The thumbnail resources changed while rendering.");
		return {};
	}
	auto FThumbnailDrawContext::SubmitViewFamily(FThumbnailPreviewScene& Scene, const FThumbnailPreviewView& View, DPrimitiveComponent& Primitive) -> void
	{
		if (!Impl->DrawOutput) return Fail("The thumbnail draw has no output.");
		// Retain this mesh's requests when unbinding drops the component's observers.
		// Its next binding reattaches to the same material PSO work.
		const auto& Data = Primitive.GetPSOPrecacheComponentData();
		const bool Pending = Primitive.CheckPSOPrecachingAndBoostPriority(EPSOPrecachePriority::Highest);
		const auto Requests = Data.GetMaterialPSOPrecacheRequestIDs();
		Impl->ComponentPSOs.assign(Requests.begin(), Requests.end());
		if (IsComponentPSOPrecachingEnabled() && !Data.IsReadyForProxyCreation())
		{
			if (!Pending) return Fail(Primitive.GetPSOPrecacheDiagnostic().empty()
				? "Thumbnail component PSO preparation failed." : Primitive.GetPSOPrecacheDiagnostic());
			Status = EState::Waiting;
			return;
		}
		DPrimitiveComponent::ProcessPSOPrecacheRequests(Scene.GetWorld());
		if (!Primitive.HasSceneProxy())
		{
			Status = EState::Waiting;
			return;
		}
		auto Submitted = Impl->DrawOutput->SubmitViewFamily(Scene, View);
		if (!Submitted) return Fail(Submitted.error());
		Result = std::move(*Submitted);
		Status = EState::Ready;
	}
	auto FThumbnailDrawContext::SubmitImage(FThumbnailImageRenderer Image) -> void
	{
		if (!Impl->DrawOutput) return Fail("The thumbnail draw has no output.");
		auto Submitted = Impl->DrawOutput->SubmitImage(std::move(Image));
		if (!Submitted) return Fail(Submitted.error());
		Result = std::move(*Submitted);
		Status = EState::Ready;
	}
} // namespace Durin
