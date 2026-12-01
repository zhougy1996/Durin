#include "Client/SceneViewport.h"
#include "Client/SceneViewportRendering.h"
#include "Rendering/ViewportPresentation.h"
#include "DynamicRHI.h"

#include "Application/MonaApplication.h"
#include "Rendering/MonaRenderer.h"
#include "Widgets/MWindow.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "IRendererModule.h"

namespace Durin
{
	namespace
	{
		void FinishWindowDraw(FRHICommandListImmediate& Commands, const FViewportRHIRef& WindowTarget,
			FRHITexture* Target, ERenderViewResult Outcome, const std::shared_ptr<FViewportOutputReceipt>& Receipt, uint64 Generation)
		{
			if (!Target)
			{
				Commands.EndDrawingViewport(WindowTarget, false, false);
				return;
			}
			if (Outcome == ERenderViewResult::RendererResourcesPending)
			{
				FRHIRenderPassInfo Clear;
				Clear.RenderTargetLayout.NumColorRenderTargets = 1;
				auto& Attachment = Clear.RenderTargetLayout.ColorAttachments[0].RenderTarget;
				Attachment.Format = Target->GetFormat();
				Attachment.FinalLayout = ERHITextureLayout::Present;
				Attachment.FinalAccess = ERHIAccess::Present;
				Clear.ColorRenderTargets[0] = Target;
				Clear.ColorClearValues[0] = FClearValueBinding(0.f, 0.f, 0.f, 1.f);
				Commands.BeginRenderPass(Clear, "PendingSceneWindow");
				Commands.EndRenderPass();
				Commands.EndDrawingViewport(WindowTarget, true, false);
				return;
			}
			EndDrawingViewportWithReceipts(Commands, WindowTarget, Outcome == ERenderViewResult::Success,
				{{Receipt, Generation}});
		}
	}

	void BeginRenderingViewport(IRendererModule& Renderer, const std::shared_ptr<FSceneViewport>& Viewport, FSceneViewFamily Family)
	{
		const bool bStatistics = Viewport->ConsumePrimaryViewStatisticsRequest();
		const bool bCapture = Viewport->ConsumeRenderGraphCaptureRequest();
		if (bStatistics && Family.StatisticsScope == EViewStatisticsScope::None)
			Family.StatisticsScope = EViewStatisticsScope::PrimaryView;
		Family.bCaptureGraph |= bCapture;

		const auto Generation = Viewport->GetSceneGeneration();
		const auto Receipt = Viewport->GetOutputReceipt();
		auto OnRendered = [Viewport, Generation, Receipt, bStatistics, bCapture](FSceneViewFamilyResult Result, bool bHasTarget = true) {
			const bool bSuccess = Result.Result == ERenderViewResult::Success;
			if (bStatistics)
			{
				const bool bAvailable = bSuccess && !Result.PerViewStatistics.empty();
				Viewport->PublishRenderStatistics_RenderThread(bAvailable ? Result.PerViewStatistics.front() : FSceneViewStatistics{}, bAvailable);
			}
			if (bCapture) Viewport->PublishRenderGraphCapture_RenderThread(std::move(Result.GraphCapture), bSuccess);
			if (bHasTarget)
			{
				Viewport->PublishRenderOutcome_RenderThread(Generation, Result.Result);
				Receipt->RecordProduced(bSuccess ? Generation : 0);
			}
		};
		if (Family.RenderTarget)
		{
			Renderer.BeginRenderingViewFamily(std::move(Family), std::move(OnRendered));
			return;
		}

		const auto WindowTarget = Viewport->GetRHIViewport();
		const auto Texture = Viewport->GetRenderTargetRHI();
		Family.GetViewPreparation = [Viewport, Count = Family.GetViews().size()](size_t Index, const FSceneView&) {
			return Viewport->GetViewPreparation_RenderThread(Index, Count);
		};
		FViewFamilyOutput Output;
		Output.AcquireOutput = [WindowTarget, Texture](FRHICommandListImmediate& Commands) -> FTextureRHIRef {
			if (!WindowTarget) return Texture;
			Commands.BeginDrawingViewport(WindowTarget, nullptr);
			return GDynamicRHI->RHIGetViewportBackBuffer(WindowTarget);
		};
		Output.FinishOutput = [WindowTarget, Receipt, Generation, OnRendered = std::move(OnRendered)](
			FRHICommandListImmediate& Commands, FRHITexture* Target, FSceneViewFamilyResult Result) {
			const auto Outcome = Result.Result;
			OnRendered(std::move(Result), Target != nullptr);
			if (WindowTarget) FinishWindowDraw(Commands, WindowTarget, Target, Outcome, Receipt, Generation);
		};
		Renderer.BeginRenderingViewFamily(std::move(Family), std::move(Output));
	}

	auto FSceneViewport::QueryPresentation(uint64 Generation, const MWindow* CompositionWindow) const -> EScenePresentationState
	{
		if (!Generation || Generation != SceneGeneration) return EScenePresentationState::Pending;
		if (FailedSceneGeneration.load() == Generation) return EScenePresentationState::Failed;
		const auto OwnedWindow = Window.lock();
		const auto* PresentingWindow = IsWindowBacked() ? OwnedWindow.get() : CompositionWindow;
		if (!PresentingWindow || !Mona::FMonaApplication::IsInitialized()) return EScenePresentationState::Pending;
		const auto* Renderer = Mona::FMonaApplication::Get().GetRenderer();
		return Renderer && Renderer->IsOutputPresented(*PresentingWindow, *OutputReceipt, Generation)
			? EScenePresentationState::Presented : EScenePresentationState::Pending;
	}

	auto FSceneViewport::PublishRenderOutcome_RenderThread(uint64 Generation, ERenderViewResult Result) -> void
	{
		FailedSceneGeneration = Result != ERenderViewResult::Success && Result != ERenderViewResult::RendererResourcesPending ? Generation : 0;
	}
	auto FSceneViewport::RenderViewFamily_RenderThread(IRendererModule& Renderer, FRHICommandListImmediate& Commands,
		FSceneViewFamily Family, FRHITexture* Output) -> FSceneViewFamilyResult
	{
		Family.GetViewPreparation = [this, Count = Family.GetViews().size()](size_t Index, const FSceneView&) {
			return GetViewPreparation_RenderThread(Index, Count);
		};
		return Renderer.RenderViewFamily_RenderThread(Commands, Family, Output);
	}

	auto FSceneViewport::GetViewPreparation_RenderThread(size_t ViewIndex, size_t ViewCount) -> FRenderResourcePreparation
	{
		CheckRenderingThread();
		if (ViewIndex == 0)
		{
			const bool Requested = bResourcePreparationRequested.exchange(false);
			const bool Active = ResourcePreparations.front().IsValid();
			if (Requested || ViewCount != ResourcePreparations.size())
			{
				ResourcePreparations.assign(ViewCount, {});
				if (Requested || Active)
					for (auto& Preparation : ResourcePreparations) Preparation = FRenderResourcePreparation::Create();
			}
		}
		auto& ResourcePreparation = ResourcePreparations.at(ViewIndex);
		if (ResourcePreparation.GetProgress().State == ERenderResourcePreparationState::Stale)
			ResourcePreparation = FRenderResourcePreparation::Create();
		return ResourcePreparation;
	}

	auto FSceneViewport::CreateWindowBacked(
		FViewportClient* InViewportClient,
		const std::shared_ptr<MWindow>& InWindow) -> std::shared_ptr<FSceneViewport>
	{
		return std::shared_ptr<FSceneViewport>(new FSceneViewport(InViewportClient, InWindow));
	}

	auto FSceneViewport::CreateOffscreen(
		FViewportClient* InViewportClient,
		FSceneInterface* InRenderScene) -> std::shared_ptr<FSceneViewport>
	{
		return std::shared_ptr<FSceneViewport>(new FSceneViewport(InViewportClient, InRenderScene));
	}

	FSceneViewport::FSceneViewport(FViewportClient* InViewportClient, const std::shared_ptr<MWindow>& InWindow)
		: FViewport(InViewportClient)
		, OutputPolicy(EOutputPolicy::Window)
		, Window(InWindow)
	{
	}

	FSceneViewport::FSceneViewport(FViewportClient* InViewportClient, FSceneInterface* InRenderScene)
		: FViewport(InViewportClient)
		, OutputPolicy(EOutputPolicy::Offscreen)
		, RenderScene(InRenderScene)
	{
	}

	auto FSceneViewport::InitializeViewState(
		IRendererModule* RendererModule) -> void
	{
		if (!ViewStateOwner && RendererModule != nullptr)
			ViewStateOwner = RendererModule->CreateViewState();
	}

	auto FSceneViewport::ReleaseViewState() -> void
	{
		ViewStateOwner.Reset();
	}

	auto FSceneViewport::RequestHistoryReset() const -> void
	{
		bHistoryResetRequested = true;
	}

	auto FSceneViewport::ConsumeHistoryReset() const -> bool
	{
		const bool bRequested = bHistoryResetRequested;
		bHistoryResetRequested = false;
		return bRequested;
	}

	auto FSceneViewport::PrepareDisplay(const FVector2f& DesiredSize) -> void
	{
		check(!IsWindowBacked());
		OffscreenExtent = SanitizeDisplayExtent(DesiredSize);
		UpdateRHIViewport();
	}

	auto FSceneViewport::UpdateRHIViewport() -> void
	{
		if (IsWindowBacked())
		{
			const std::shared_ptr<MWindow> WindowPtr = Window.lock();
			if (WindowPtr == nullptr)
			{
				ViewportRHI = nullptr;
				return;
			}

			if (Mona::FMonaRenderer* Renderer = Mona::FMonaApplication::Get().GetRenderer())
			{
				ViewportRHI = Renderer->PrepareViewportForDraw(*WindowPtr);
			}
			return;
		}

		const uint32 Width = static_cast<uint32>(OffscreenExtent.x);
		const uint32 Height = static_cast<uint32>(OffscreenExtent.y);
		if (RenderTargetRHI == nullptr || RenderTargetRHI->GetSizeX() != Width || RenderTargetRHI->GetSizeY() != Height)
		{
			FRHITextureCreateDesc Desc = FRHITextureCreateDesc::Create2D(
				"SceneViewportRenderTarget", Width, Height, EPixelFormat::SRGBA8_UNORM);
			Desc.AddFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource);
			// Resource creation also touches the immediate timeline. Serialize it
			// behind earlier render work (including ImGui's recorded buffer locks).
			const auto Result = std::make_shared<FTextureRHIRef>();
			ENQUEUE_RENDER_COMMAND(CreateSceneViewportRenderTarget)(
				[Desc, Result](FRHICommandListImmediate& CommandList) {
					*Result = GDynamicRHI->RHICreateTexture(CommandList, Desc);
					if (*Result)
					{
						const std::array Transition{FRHITextureTransition::Whole(
							*Result, ERHIAccess::Discard,
							ERHIAccess::GraphicsShaderRead)};
						CommandList.TransitionTextures(Transition);
					}
				});
			if (!IsInRenderingThread())
			{
				FRenderCommandFence Fence;
				Fence.BeginFence();
				Fence.Wait();
			}
			RenderTargetRHI = std::move(*Result);
		}
		ViewportRHI = nullptr;
	}

	auto FSceneViewport::IsWindowBacked() const -> bool
	{
		return OutputPolicy == EOutputPolicy::Window;
	}

	auto FSceneViewport::GetDesiredSize() const -> FVector2f
	{
		if (IsWindowBacked())
		{
			if (const std::shared_ptr<MWindow> WindowPtr = Window.lock())
			{
				return SanitizeDisplayExtent(WindowPtr->GetViewportSize());
			}
			return SanitizeDisplayExtent({});
		}
		return OffscreenExtent;
	}

	auto FSceneViewport::GetRenderTargetRHI() const -> const FTextureRHIRef&
	{
		return RenderTargetRHI;
	}

	auto FSceneViewport::GetDisplayTexture() const -> const FTextureRHIRef&
	{
		return RenderTargetRHI;
	}

	auto FSceneViewport::PublishRenderStatistics_RenderThread(
		const FSceneViewStatistics& Statistics,
		bool bAvailable) -> void
	{
		check(IsInRenderingThread());
		std::scoped_lock Lock(StatisticsMutex);
		if (StatisticsSnapshot.Revision != std::numeric_limits<uint64>::max())
			++StatisticsSnapshot.Revision;
		StatisticsSnapshot.bAvailable = bAvailable;
		StatisticsSnapshot.Statistics = bAvailable
			? Statistics
			: FSceneViewStatistics{};
	}

	auto FSceneViewport::GetRenderStatisticsSnapshot() const
		-> FSceneViewportStatisticsSnapshot
	{
		std::scoped_lock Lock(StatisticsMutex);
		return StatisticsSnapshot;
	}

	auto FSceneViewport::RequestRenderGraphCapture() -> void
	{
		bRenderGraphCaptureRequested.store(true, std::memory_order_release);
	}

	auto FSceneViewport::ConsumeRenderGraphCaptureRequest() -> bool
	{
		return bRenderGraphCaptureRequested.exchange(
			false, std::memory_order_acq_rel);
	}

	auto FSceneViewport::PublishRenderGraphCapture_RenderThread(
		std::shared_ptr<const FRDGCapture> Capture,
		bool bAvailable) -> void
	{
		check(IsInRenderingThread());
		std::scoped_lock Lock(RenderGraphMutex);
		if (RenderGraphSnapshot.Revision != std::numeric_limits<uint64>::max())
			++RenderGraphSnapshot.Revision;
		RenderGraphSnapshot.bAvailable = bAvailable && Capture != nullptr;
		RenderGraphSnapshot.Capture = RenderGraphSnapshot.bAvailable
			? std::move(Capture) : nullptr;
	}

	auto FSceneViewport::GetRenderGraphSnapshot() const
		-> FSceneViewportRenderGraphSnapshot
	{
		std::scoped_lock Lock(RenderGraphMutex);
		return RenderGraphSnapshot;
	}

	auto FSceneViewport::SanitizeDisplayExtent(const FVector2f& DesiredSize) -> FVector2f
	{
		return {
			static_cast<float>(FMath::Max(8, FMath::CeilToInt(DesiredSize.x))),
			static_cast<float>(FMath::Max(8, FMath::CeilToInt(DesiredSize.y)))
		};
	}
}
