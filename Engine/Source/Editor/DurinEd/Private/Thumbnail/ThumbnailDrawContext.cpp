#include "Thumbnail/ThumbnailDrawContext.h"
#include "Thumbnail/ThumbnailRenderer.h"
#include "DObject/Object.h"
#include "Thumbnail/ThumbnailRenderTarget.h"
#include "DObject/WeakObjectPtr.h"
#include "Rendering/SkyLightSceneProxy.h"

namespace Durin
{
	struct FThumbnailDrawContext::FImpl
	{
		TWeakObjectPtr<DObject> Object;
		FThumbnailRenderTarget* DrawOutput = nullptr;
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
		if (Status != EState::Submitted) return std::unexpected("The thumbnail draw has not been submitted.");
		if (!Object) return std::unexpected("The submitted thumbnail asset is unavailable.");
		if (SkyStatus && (SkyStatus->State.load() != ESkyLightUpdateState::Ready
			|| SkyStatus->CompletedUpdates.load() != SkyPublication || Result.UsedFallbackEnvironment()))
			return std::unexpected("The thumbnail studio lighting changed or was unavailable while rendering.");
		if (Impl->Validator && !Impl->Validator())
			return std::unexpected("The thumbnail resources changed while rendering.");
		return {};
	}
	auto FThumbnailDrawContext::GetOutputSettings() const -> const FAssetThumbnailOutputSettings&
	{
		check(Impl->DrawOutput);
		return Impl->DrawOutput->GetOutputSettings();
	}
	auto FThumbnailDrawContext::SubmitViewFamily(FThumbnailPreviewScene& Scene, const FThumbnailPreviewView& View) -> void
	{
		if (!Impl->DrawOutput) return Fail("The thumbnail draw has no output.");
		auto Submitted = Impl->DrawOutput->SubmitViewFamily(Scene, View);
		if (!Submitted) return Fail(Submitted.error());
		Result = std::move(*Submitted);
		Status = EState::Submitted;
	}
	auto FThumbnailDrawContext::SubmitImage(FThumbnailImageRenderer Image) -> void
	{
		if (!Impl->DrawOutput) return Fail("The thumbnail draw has no output.");
		auto Submitted = Impl->DrawOutput->SubmitImage(std::move(Image));
		if (!Submitted) return Fail(Submitted.error());
		Result = std::move(*Submitted);
		Status = EState::Submitted;
	}
} // namespace Durin
