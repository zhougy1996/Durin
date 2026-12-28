#include "Client/SceneViewport.h"
#include "RHITransition.h"
#include "Client/SceneViewportRendering.h"
#include "Rendering/ViewportPresentation.h"
#include "DynamicRHI.h"

#include "Application/MonaApplication.h"
#include "Rendering/MonaRenderer.h"
#include "Widgets/MWindow.h"
#include "Widgets/MViewport.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "IRendererModule.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		void FinishWindowDraw(FRHICommandListImmediate& Commands, const FViewportRHIRef& WindowTarget,
			FRHITexture* Target, ERenderViewResult Outcome, const std::shared_ptr<FViewportOutputReceipt>& Receipt,
			uint64 Generation, const Mona::FOverlayDraw& Overlay)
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
				Clear.ColorRenderTargets[0] = Target;
				Clear.ColorClearValues[0] = FClearValueBinding(0.f, 0.f, 0.f, 1.f);
				Commands.Transition({Target, ERHIAccess::Discard, ERHIAccess::ColorAttachmentReadWrite});
				Commands.BeginRenderPass(Clear, "PendingSceneWindow");
				Commands.EndRenderPass();
				Commands.Transition({Target, ERHIAccess::ColorAttachmentReadWrite, ERHIAccess::Present});
				Commands.EndDrawingViewport(WindowTarget, true, false);
				return;
			}
			FConsumedViewportOutputs Outputs;
			Outputs.Receipts.emplace_back(Receipt, Generation);
			if (Outcome == ERenderViewResult::Success && Overlay) Overlay(Commands, Target, Outputs);
			EndDrawingViewportWithReceipts(Commands, WindowTarget, Outcome == ERenderViewResult::Success, std::move(Outputs));
		}
	}

	void BeginRenderingViewport(IRendererModule& Renderer, const std::shared_ptr<FSceneViewport>& Viewport,
		FSceneViewFamily Family, Mona::FOverlayDraw Overlay)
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
			if (bCapture) Viewport->PublishRenderGraphCapture_RenderThread(std::move(Result.GraphCapture), bSuccess, std::move(Result.InstanceCulling));
			if (bHasTarget)
			{
				Receipt->RecordProduced(bSuccess ? Generation : 0,
					!bSuccess && Result.Result != ERenderViewResult::RendererResourcesPending);
			}
		};
		if (Family.RenderTarget)
		{
			Renderer.BeginRenderingViewFamily(std::move(Family), std::move(OnRendered), Viewport.get());
			return;
		}

		const auto WindowTarget = Viewport->GetRHIViewport();
		FViewFamilyOutput Output;
		if (WindowTarget)
		{
			Output.AcquireOutput = [WindowTarget](FRHICommandListImmediate& Commands) -> FTextureRHIRef {
				Commands.BeginDrawingViewport(WindowTarget, nullptr);
				return GDynamicRHI->RHIGetViewportBackBuffer(WindowTarget);
			};
		}
		else Family.RenderTarget = Viewport->GetRenderTargetRHI();
		Output.FinishOutput = [WindowTarget, Receipt, Generation, OnRendered = std::move(OnRendered), Overlay = std::move(Overlay)](
			FRHICommandListImmediate& Commands, FRHITexture* Target, FSceneViewFamilyResult Result) {
			const auto Outcome = Result.Result;
			OnRendered(std::move(Result), Target != nullptr);
			if (WindowTarget) FinishWindowDraw(Commands, WindowTarget, Target, Outcome, Receipt, Generation, Overlay);
			// Auxiliary views have no present boundary. Hand off each completed family
			// before the next preview can exhaust a finite native command-buffer pool.
			else Commands.ImmediateFlush(EImmediateFlushType::DispatchToRHIThread, ERHISubmitFlags::SubmitToGPU);
		};
		Renderer.BeginRenderingViewFamily(std::move(Family), std::move(Output), Viewport.get());
	}

	auto FSceneViewport::FindPresentationWindow() const -> std::shared_ptr<MWindow>
	{
		if (IsWindowBacked()) return Window.lock();
		const auto Widget = ViewportWidget.lock();
		if (!Widget || !Widget->IsMounted() || Widget->IsEffectivelyCollapsed() || Widget->GetDisplaySource().get() != this) return {};
		auto Host = Mona::FMonaApplication::FindWidgetWindow(Widget);
		return Host && !Host->IsMinimized() ? Host : nullptr;
	}

	auto FSceneViewport::QueryPresentation(uint64 Generation) const -> EScenePresentationState
	{
		if (!Generation || Generation != SceneGeneration) return EScenePresentationState::Pending;
		if (OutputReceipt->HasFailed()) return EScenePresentationState::Failed;
		const auto PresentingWindow = FindPresentationWindow();
		if (!PresentingWindow || !Mona::FMonaApplication::IsInitialized()) return EScenePresentationState::Pending;
		const auto* Renderer = Mona::FMonaApplication::Get().GetRenderer();
		return Renderer && Renderer->IsOutputPresented(*PresentingWindow, *OutputReceipt, Generation)
			? EScenePresentationState::Presented : EScenePresentationState::Pending;
	}

	auto FSceneViewport::CreateWindowBacked(
		FViewportClient* InViewportClient,
		const std::shared_ptr<MWindow>& InWindow) -> std::shared_ptr<FSceneViewport>
	{
		return std::shared_ptr<FSceneViewport>(new FSceneViewport(InViewportClient, InWindow));
	}

	auto FSceneViewport::CreateOffscreen(FViewportClient* Client, const std::shared_ptr<MViewport>& Widget,
		FSceneInterface* Scene) -> std::shared_ptr<FSceneViewport>
	{
		auto Viewport = std::shared_ptr<FSceneViewport>(new FSceneViewport(Client, Scene));
		if (Widget)
		{
			Viewport->ViewportWidget = Widget;
			Widget->SetDisplaySource(Viewport);
		}
		return Viewport;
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

	void FSceneViewStateInterface::DetachOwner()
	{
		CheckGameThread();
		check(Owner && Owner->Reference == this);
		Owner->Reference = nullptr;
		Owner = nullptr;
	}

	auto FSceneViewStateReference::Allocate(IRendererModule& Renderer) -> void
	{
		if (!GetReference()) *this = Renderer.AllocateViewState();
	}

	auto FSceneViewport::InitializeViewState(
		IRendererModule* RendererModule) -> void
	{
		if (RendererModule) ViewState.Allocate(*RendererModule);
	}

	auto FSceneViewport::ReleaseViewState() -> void
	{
		ViewState.Destroy();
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
			if (WindowPtr == nullptr || WindowPtr->IsRetainedSurface())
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
			// behind earlier render work.
			const auto Result = std::make_shared<FTextureRHIRef>();
			ENQUEUE_RENDER_COMMAND(CreateSceneViewportRenderTarget)(
				[Desc, Result](FRHICommandListImmediate& CommandList) {
					*Result = GDynamicRHI->RHICreateTexture(CommandList, Desc);
					if (*Result)
					{
						CommandList.Transition({*Result, ERHIAccess::Discard, ERHIAccess::GraphicsShaderRead});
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
		bool bAvailable, FInstanceCullingCapture InstanceCulling) -> void
	{
		check(IsInRenderingThread());
		std::scoped_lock Lock(RenderGraphMutex);
		if (RenderGraphSnapshot.Revision != std::numeric_limits<uint64>::max())
			++RenderGraphSnapshot.Revision;
		RenderGraphSnapshot.bAvailable = bAvailable && Capture != nullptr;
		RenderGraphSnapshot.InstanceCulling = RenderGraphSnapshot.bAvailable ? std::move(InstanceCulling) : FInstanceCullingCapture{};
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
