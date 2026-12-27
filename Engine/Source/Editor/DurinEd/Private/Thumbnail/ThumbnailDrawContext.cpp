#include "Thumbnail/ThumbnailDrawContext.h"
#include "Profiling/Profiling.h"
#include "Tasks/TaskScheduler.h"
#include "Thumbnail/ThumbnailRenderer.h"
#include "DObject/Object.h"
#include "Thumbnail/ThumbnailRenderTarget.h"
#include "PSOPrecacheMaterial.h"
#include "Thumbnail/ThumbnailPreviewScene.h"
#include "DObject/WeakObjectPtr.h"
#include "DObject/Package.h"
#include "DObject/ObjectThumbnail.h"
#include "Image/ImageEncoder.h"
#include "Asset/AssetCompilingManager.h"
#include "Asset/StreamableHandle.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "DynamicRHI.h"
#include "Engine/Engine.h"
#include "IRendererModule.h"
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
	auto FThumbnailDrawContext::GenerateForSave(DThumbnailRenderer& Renderer, DObject& Asset, FObjectThumbnail& Out) -> bool
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Thumbnail.Save.Generate");
		FThumbnailDrawContext Draw(&Asset);
		FAssetCompilingManager::Get().FinishCompilationForObject(Asset);
		// A renderer may also be waiting on its preview mesh, shaders or GPU resources.
		const auto Deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
		for (;;)
		{
			const auto Ready = Renderer.PrepareDraw(&Asset, Draw);
			if (!Ready) return false;
			if (*Ready) break;
			if (std::chrono::steady_clock::now() >= Deadline) return false;
			ProcessAsyncLoading();
			FAssetCompilingManager::Get().ProcessAsyncTasks(true);
			ProcessThreadUntilIdle();
			// A synchronous save holds the editor frame open, including pending sky and PSO work.
			if (auto* Module = GEngine ? GEngine->GetRendererModule() : nullptr)
				EnqueueRenderCommand("AdvanceSaveThumbnailResources", [Module](FRHICommandListImmediate& Commands) {
					if (GDynamicRHI) GDynamicRHI->RHICollectCompletedResources();
					Module->BeginFrame_RenderThread(Commands);
				});
			FlushRenderingCommands();
			if (!IsValid(&Asset) || !IsValid(&Renderer)) return false;
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		}

		FThumbnailRenderTarget Output;
		if (!Output.IsAvailable()) return false;
		Draw.DrawPrepared(Renderer, &Asset, Output);
		if (!Draw.Validate()) return false;
		const auto CaptureDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
		do
		{
			// A synchronous save holds the editor frame open. Progress its readback explicitly.
			EnqueueRenderCommand("PollSaveThumbnail", [](FRHICommandListImmediate& Commands) { Commands.PollReadbacks(); });
			auto Capture = Draw.Result.PollCapture();
			if (!Capture) return false;
			if (*Capture)
			{
				const auto& Size = Output.GetOutputSettings();
				Out.Width = Size.Width;
				Out.Height = Size.Height;
				return Draw.Validate() && Image::EncodeRgba8Png(**Capture, Size.Width, Size.Height, Out.CompressedImageData);
			}
			FlushRenderingCommands();
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		} while (std::chrono::steady_clock::now() < CaptureDeadline);
		return false;
	}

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
