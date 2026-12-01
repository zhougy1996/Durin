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
#include "RenderPipelineCreation.h"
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
			case ERenderViewResult::RendererResourcesUnavailable:
			case ERenderViewResult::RendererResourcesPending:
				return "The rendered-thumbnail renderer resources are unavailable.";
			case ERenderViewResult::RequiredEnvironmentUnavailable:
				return "The rendered-thumbnail view environment is unavailable.";
			}
			return "The rendered-thumbnail renderer returned an unknown failure.";
		}
	} // namespace

	struct FAsyncObjectThumbnail::FState
	{
		// A completed empty result requests a fresh draw after resource preparation.
		using FResult = std::expected<std::optional<FByteBuffer>, std::string>;
		TPromise<FResult> Promise;
		TFuture<FResult> Future = Promise.GetFuture();
		std::atomic<bool> PollInFlight = false;
		std::shared_ptr<FRHITextureReadback> Readback;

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
					if (Readback->TakePixels(Pixels)) Promise.SetValue(std::move(Pixels));
					else Promise.SetValue(std::unexpected("The thumbnail readback completed without pixels."));
					Readback.reset();
					break;
				}
				case ERHITextureReadbackState::Pending:
					break;
				default:
					Promise.SetValue(std::unexpected("Failed to read back the rendered-thumbnail output."));
					Readback.reset();
					break;
				}
			}
			PollInFlight.store(false);
		}

		~FState() { if (Readback) Readback->Cancel(); }
	};

	FThumbnailRenderTarget::FThumbnailRenderTarget(FAssetThumbnailOutputSettings Output) : Settings(Output)
	{
		checkf(IsInGameThread(), "Thumbnail render targets belong to the game thread.");
		if (!Output.Width || !Output.Height || !GDynamicRHI)
		{
			Error = "Thumbnail output dimensions or renderer are unavailable.";
			return;
		}
		auto Desc = FRHITextureCreateDesc::Create2D("RenderedAssetThumbnailOutput", Output.Width, Output.Height, EPixelFormat::SRGBA8_UNORM);
		Desc.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource | ETextureCreateFlags::CPUReadback);
		Target = RHICreateTexture(Desc);
		if (!Target) Error = "Failed to create the thumbnail render target.";
	}

	auto FAsyncObjectThumbnail::NeedsRedraw() const -> bool
	{
		if (!State || !State->Future.IsReady()) return false;
		const auto& Result = State->Future.Get();
		return Result && !Result->has_value();
	}

	auto FThumbnailRenderTarget::SubmitViewFamily(FThumbnailPreviewScene& Scene, const FThumbnailPreviewView& View) const -> std::expected<FAsyncObjectThumbnail, std::string>
	{
		checkf(IsInGameThread(), "Rendered thumbnail capture must start on the game thread.");
		auto* Renderer = GEngine ? GEngine->GetRendererModule() : nullptr;
		if (!IsAvailable() || !Renderer || !Scene.GetRenderScene())
			return std::unexpected("The thumbnail view family has no renderer, scene or output.");
		auto FamilyView = BuildView(Settings, View);
		if (!FamilyView) return std::unexpected("The rendered-thumbnail preview view is invalid.");
		auto Capture = std::make_shared<FAsyncObjectThumbnail::FState>();
		FViewFamilyOutput Output;
		Output.AcquireOutput = [Target = Target](FRHICommandListImmediate&) { return Target; };
		Output.FinishOutput = [Weak = std::weak_ptr(Capture)](FRHICommandListImmediate& Commands, FRHITexture* Target, FSceneViewFamilyResult Result) {
			auto Capture = Weak.lock();
			if (!Capture) return;
			if (Result.Result == ERenderViewResult::RendererResourcesPending)
			{
				Capture->Promise.SetValue(std::nullopt);
				return;
			}
			if (Result.Result == ERenderViewResult::Success)
				Capture->Readback = Commands.EnqueueTextureReadback(Target);
			if (!Capture->Readback)
				Capture->Promise.SetValue(std::unexpected(Result.Result == ERenderViewResult::Success
					? "Unable to enqueue thumbnail readback." : GetRenderFailureDiagnostic(Result.Result)));
		};
		Renderer->BeginRenderingViewFamily(FSceneViewFamily(Scene.GetRenderScene(), std::move(*FamilyView)), std::move(Output));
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
		auto Capture = std::make_shared<FAsyncObjectThumbnail::FState>();
		ENQUEUE_RENDER_COMMAND(RenderAssetThumbnailPreview)(
			[Weak = std::weak_ptr(Capture), ImageRenderer = std::move(ImageRenderer), Output = Target](
				FRHICommandListImmediate& CommandList
			) mutable {
				auto Capture = Weak.lock();
				if (!Capture) return;
				std::shared_ptr<FRHITextureReadback> Readback;
				bool bPending = false;
				FPreparedShaderMapScope PreparedShaders;
				FRenderPipelinePreparationBatch Batch;
				CommandList.SwitchPipeline(ERHIPipeline::Graphics);
				const bool bRendered = ImageRenderer(CommandList, Output);
				bPending = Batch.HasResourcePending();
				if (!bPending && bRendered)
					Readback = CommandList.EnqueueTextureReadback(Output);
				// Accepted drawing/readback already carries PSO execution dependencies.
				// Only retry when no output was submitted or a CPU resource is missing.
				if (!Readback) bPending |= FRenderPipelinePreparationBatch::HasPending();
				if (bPending) Capture->Promise.SetValue(std::nullopt);
				else if (!Readback) Capture->Promise.SetValue(std::unexpected("Thumbnail image rendering or readback failed."));
				else Capture->Readback = std::move(Readback);
			}
		);
		return FAsyncObjectThumbnail(std::move(Capture));
	}

	auto FAsyncObjectThumbnail::PollCapture() -> std::expected<std::optional<FByteBuffer>, std::string>
	{
		checkf(IsInGameThread(), "Thumbnail readback polling belongs to the game thread.");
		if (!State || !State->Future.IsValid()) return std::nullopt;
		if (State->Future.IsReady())
		{
			const auto& Result = State->Future.Get();
			if (!Result) return std::unexpected(Result.error());
			if (!Result->has_value()) return std::nullopt;
			return State->Future.Consume();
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
