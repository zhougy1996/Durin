#include "Thumbnail/ThumbnailRenderTarget.h"
#include "Thumbnail/ThumbnailPreviewScene.h"

#include "DynamicRHI.h"
#include "Engine/Engine.h"
#include "IRendererModule.h"
#include "Rendering/SceneInterface.h"
#include "Math/Operations.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "RenderResourcePreparation.h"
#include "SceneViewProjection.h"
#include "Threading/Future.h"

namespace Durin
{
	namespace
	{
		auto BuildView(
			const FAssetThumbnailOutputSettings& Output,
			const FThumbnailPreviewView& Preview
		) -> std::optional<FSceneViewInitOptions>
		{
			FSceneViewInitOptions View;
			View.MaterialTimeSeconds = 0.0;
			const FVector3 Eye(
				Preview.CameraPosition[0],
				Preview.CameraPosition[1],
				Preview.CameraPosition[2]
			);
			const FVector3 Forward(
				Preview.CameraForward[0],
				Preview.CameraForward[1],
				Preview.CameraForward[2]
			);
			const FVector3 Right(
				Preview.CameraRight[0],
				Preview.CameraRight[1],
				Preview.CameraRight[2]
			);
			const FVector3 Up(
				Preview.CameraUp[0],
				Preview.CameraUp[1],
				Preview.CameraUp[2]
			);
			View.ViewLocation = Eye;
			View.ViewMatrix[0][0] = Forward.x;
			View.ViewMatrix[1][0] = Forward.y;
			View.ViewMatrix[2][0] = Forward.z;
			View.ViewMatrix[3][0] = -Math::Dot(Forward, Eye);
			View.ViewMatrix[0][1] = Right.x;
			View.ViewMatrix[1][1] = Right.y;
			View.ViewMatrix[2][1] = Right.z;
			View.ViewMatrix[3][1] = -Math::Dot(Right, Eye);
			View.ViewMatrix[0][2] = Up.x;
			View.ViewMatrix[1][2] = Up.y;
			View.ViewMatrix[2][2] = Up.z;
			View.ViewMatrix[3][2] = -Math::Dot(Up, Eye);

			const float AspectRatio = static_cast<float>(Output.Width)
									  / static_cast<float>(Output.Height);
			const float NearClip = static_cast<float>(Preview.NearClipDistance);
			const float FarClip = static_cast<float>(Preview.FarClipDistance);
			const bool bValidProjection = SceneViewProjection::BuildPerspectiveProjection(
				Preview.VerticalFieldOfViewDegrees, AspectRatio, NearClip, FarClip,
				ESceneDepthConvention::ReversedZ, View.ProjectionMatrix
			);
			if (!bValidProjection) return std::nullopt;
			View.NearClipDistance = NearClip;
			View.FarClipDistance = FarClip;
			View.DepthConvention = ESceneDepthConvention::ReversedZ;
			View.UnconstrainedViewRect = {0, 0, Output.Width, Output.Height};
			View.Settings.Mode.LODMode = Preview.bForceLOD0 ? EViewLODMode::ForceLOD0 : EViewLODMode::Automatic;
			View.ClearColor = {
				Preview.ClearRed,
				Preview.ClearGreen,
				Preview.ClearBlue,
				Preview.ClearAlpha
			};
			return View;
		}

		auto GetRenderFailureDiagnostic(ERenderViewResult Result) -> std::string
		{
			switch (Result)
			{
			case ERenderViewResult::Success:
				return {};
			case ERenderViewResult::InvalidOutput:
				return "The rendered-thumbnail output target is invalid.";
			case ERenderViewResult::RendererResourcesPending:
				return "The submitted thumbnail family did not produce an image because view resources are pending.";
			case ERenderViewResult::RendererResourcesUnavailable:
				return "The rendered-thumbnail renderer resources are unavailable.";
			}
			return "The rendered-thumbnail renderer returned an unknown failure.";
		}
	} // namespace

	struct FAsyncObjectThumbnail::FState
	{
		using FResult = std::expected<FByteBuffer, std::string>;
		std::optional<TPromise<FResult>> Promise;
		TFuture<FResult> Future;
		std::expected<FTextureRHIRef, std::string> RenderedTexture;
		bool bUsedFallbackEnvironment = false;
		std::atomic<bool> DrawFinished = false;
		std::atomic<bool> PollInFlight = false;
		std::shared_ptr<FRHITextureReadback> Readback;

		explicit FState(const FTextureRHIRef& Target)
		{
			if (EnumHasAnyFlags(Target->GetFlags(), ETextureCreateFlags::CPUReadback))
				Future = Promise.emplace().GetFuture();
		}

		auto FinishDraw(FRHICommandListImmediate& Commands, FTextureRHIRef Output) -> void
		{
			if (Promise) Readback = Commands.EnqueueTextureReadback(Output);
			RenderedTexture = std::move(Output);
			DrawFinished.store(true);
			if (Promise && !Readback) Promise->SetValue(std::unexpected("Unable to enqueue thumbnail readback."));
		}

		auto FailDraw(std::string Error) -> void
		{
			RenderedTexture = std::unexpected(Error);
			DrawFinished.store(true);
			if (Promise) Promise->SetValue(std::unexpected(std::move(Error)));
		}

		auto PollOnRenderThread() -> void
		{
			check(IsInRenderingThread());
			if (Readback)
			{
				switch (Readback->GetState())
				{
				case ERHITextureReadbackState::Ready:
				{
					FByteBuffer Pixels;
					if (Readback->TakePixels(Pixels)) Promise->SetValue(std::move(Pixels));
					else Promise->SetValue(std::unexpected("The thumbnail readback completed without pixels."));
					Readback.reset();
					break;
				}
				case ERHITextureReadbackState::Pending:
					break;
				default:
					Promise->SetValue(std::unexpected("Failed to read back the rendered-thumbnail output."));
					Readback.reset();
					break;
				}
			}
			PollInFlight.store(false);
		}

		~FState() { if (Readback) Readback->Cancel(); }
	};

	FThumbnailRenderTarget::FThumbnailRenderTarget(FAssetThumbnailOutputSettings Output, EThumbnailOutput Usage) : Settings(Output)
	{
		checkf(IsInGameThread(), "Thumbnail render targets belong to the game thread.");
		if (!Output.Width || !Output.Height || !GDynamicRHI)
		{
			Error = "Thumbnail output dimensions or renderer are unavailable.";
			return;
		}
		auto Desc = FRHITextureCreateDesc::Create2D("RenderedAssetThumbnailOutput", Output.Width, Output.Height, EPixelFormat::SRGBA8_UNORM);
		Desc.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource);
		if (Usage == EThumbnailOutput::DisplayAndReadback) Desc.AddFlags(ETextureCreateFlags::CPUReadback);
		Target = RHICreateTexture(Desc);
		if (!Target) Error = "Failed to create the thumbnail render target.";
	}

	auto FThumbnailRenderTarget::SubmitViewFamily(FThumbnailPreviewScene& Scene, const FThumbnailPreviewView& View) const -> std::expected<FAsyncObjectThumbnail, std::string>
	{
		checkf(IsInGameThread(), "Rendered thumbnail capture must start on the game thread.");
		auto* Renderer = GEngine ? GEngine->GetRendererModule() : nullptr;
		if (!IsAvailable() || !Renderer || !Scene.GetRenderScene())
			return std::unexpected("The thumbnail view family has no renderer, scene or output.");
		auto FamilyView = BuildView(Settings, View);
		if (!FamilyView) return std::unexpected("The rendered-thumbnail preview view is invalid.");
		auto Capture = std::make_shared<FAsyncObjectThumbnail::FState>(Target);
		FSceneViewFamily Family(Scene.GetRenderScene(), std::move(*FamilyView));
		Family.RenderTarget = Target;
		FViewFamilyOutput Output;
		Output.FinishOutput = [Weak = std::weak_ptr(Capture)](FRHICommandListImmediate& Commands, FRHITexture* Target, FSceneViewFamilyResult Result) {
			auto Capture = Weak.lock();
			if (!Capture) return;
			Capture->bUsedFallbackEnvironment = Result.Result == ERenderViewResult::Success && !Result.bPrimaryViewHasEnvironment;
			if (Result.Result == ERenderViewResult::Success)
				Capture->FinishDraw(Commands, FTextureRHIRef(Target));
			else
				Capture->FailDraw(GetRenderFailureDiagnostic(Result.Result));
		};
		Renderer->BeginRenderingViewFamily(std::move(Family), std::move(Output));
		return FAsyncObjectThumbnail(std::move(Capture));
	}

	auto FThumbnailRenderTarget::SubmitImage(FThumbnailImageRenderer ImageRenderer) const -> std::expected<FAsyncObjectThumbnail, std::string>
	{
		checkf(IsInGameThread(), "Rendered thumbnail capture must start on the game thread.");
		if (!IsAvailable())
		{
			return std::unexpected(Error);
		}

		if (!ImageRenderer) return std::unexpected("The thumbnail capture has no image renderer.");
		auto Capture = std::make_shared<FAsyncObjectThumbnail::FState>(Target);
		ENQUEUE_RENDER_COMMAND(RenderAssetThumbnailPreview)(
			[Weak = std::weak_ptr(Capture), ImageRenderer = std::move(ImageRenderer), Output = Target](
				FRHICommandListImmediate& CommandList
			) mutable {
				auto Capture = Weak.lock();
				if (!Capture) return;
				FPreparedShaderMapScope PreparedShaders;
				CommandList.SwitchPipeline(ERHIPipeline::Graphics);
				if (!ImageRenderer(CommandList, Output))
				{
					Capture->FailDraw("The thumbnail image renderer did not produce an output.");
					return;
				}
				Capture->FinishDraw(CommandList, Output);
			}
		);
		return FAsyncObjectThumbnail(std::move(Capture));
	}

	auto FAsyncObjectThumbnail::UsedFallbackEnvironment() const -> bool
	{
		return State && State->DrawFinished.load() && State->bUsedFallbackEnvironment;
	}

	auto FAsyncObjectThumbnail::GetRenderedTexture() const -> std::expected<FTextureRHIRef, std::string>
	{
		if (!State || !State->DrawFinished.load()) return FTextureRHIRef{};
		return State->RenderedTexture;
	}

	auto FAsyncObjectThumbnail::PollCapture() -> std::expected<std::optional<FByteBuffer>, std::string>
	{
		checkf(IsInGameThread(), "Thumbnail readback polling belongs to the game thread.");
		if (!State) return std::nullopt;
		if (!State->Promise) return std::unexpected("Pixel readback was not requested for this thumbnail.");
		if (!State->Future.IsValid()) return std::nullopt;
		if (State->Future.IsReady())
		{
			const auto& Result = State->Future.Get();
			if (!Result) return std::unexpected(Result.error());
			return std::move(*State->Future.Consume());
		}
		if (!State->PollInFlight.exchange(true))
		{
			ENQUEUE_RENDER_COMMAND(PublishThumbnailReadback)([Weak = std::weak_ptr(State)](FRHICommandListImmediate&) {
				if (auto Capture = Weak.lock()) Capture->PollOnRenderThread();
			});
		}
		return std::nullopt;
	}
} // namespace Durin
