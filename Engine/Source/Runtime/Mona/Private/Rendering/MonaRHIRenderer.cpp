#include "Rendering/MonaRHIRenderer.h"
#include "Rendering/ViewportDisplaySource.h"

#include "DynamicRHI.h"
#include "Misc/Time.h"
#include "Profiling/Profiling.h"
#include "CoreGlobals.h"
#include "RenderingThread.h"
#include "Widgets/MWindow.h"

namespace Durin::Mona
{
	constexpr int32 MIN_VIEWPORT_SIZE = 8;

	namespace
	{
		auto ViewportExtent(FVector2f Pixels) -> FIntPoint
		{
			return {FMath::Max(MIN_VIEWPORT_SIZE, FMath::CeilToInt(Pixels.x)),
				FMath::Max(MIN_VIEWPORT_SIZE, FMath::CeilToInt(Pixels.y))};
		}

		auto ExecuteViewportOperation(std::function<void()> Operation) -> void
		{
			requiref(GIsGameThreadIdInitialized && IsInGameThread(),
				"Viewport coordination requires the registered game thread.");
			if (GRHIThread)
			{
				Operation();
				return;
			}
			requiref(GRenderingThread, "Inline viewport operations require a running rendering thread.");
			std::exception_ptr Failure;
			ENQUEUE_RENDER_COMMAND(MonaInlineViewportOperation)(
				[Operation = std::move(Operation), &Failure](FRHICommandListImmediate&) {
					try { Operation(); }
					catch (...) { Failure = std::current_exception(); }
				});
			FRenderCommandFence Fence;
			Fence.BeginFence();
			Fence.Wait();
			if (Failure) std::rethrow_exception(Failure);
		}

		auto ReleaseViewportInfo(FMonaViewportInfo* Info) -> void
		{
			if (!Info) return;
			TRefCountPtr<FRHIViewport> ViewportRHI = std::move(Info->ViewportRHI);
			delete Info;
			if (!ViewportRHI) return;
			if (!GRenderingThread)
			{
				ViewportRHI = nullptr;
				return;
			}
			// Order the release after previously recorded draws. The window owner
			// keeps the native handle alive through FinishWindowDestruction.
			ENQUEUE_RENDER_COMMAND(ReleaseMonaViewport)([ViewportRHI = std::move(ViewportRHI)](FRHICommandListImmediate&) mutable {
				ViewportRHI = nullptr;
			});
		}
	}

	FMonaRHIRenderer::~FMonaRHIRenderer()
	{
		for (const auto& Info : WindowToViewportInfoMap | std::views::values)
		{
			ReleaseViewportInfo(Info);
		}
		WindowToViewportInfoMap.clear();
	}

	auto FMonaRHIRenderer::CreateViewport(const std::shared_ptr<MWindow>& Window) -> bool
	{
		if (!Window) return false;
		if (WindowToViewportInfoMap.contains(Window.get())) return true;
		const auto PlatformWindow = Window->GetNativeWindow();
		if (!PlatformWindow) return false;

		const auto Extent = ViewportExtent(Window->GetViewportSize());
		const FRHIViewportCreateInfo CreateInfo{
			.PresentationTarget = {.PlatformTarget = PlatformWindow->GetPresentationTarget()},
			.SizeX = static_cast<uint32>(Extent.x),
			.SizeY = static_cast<uint32>(Extent.y),
			.bIsFullscreen = Window->GetWindowMode() == EWindowMode::Fullscreen,
			.PreferredPixelFormat = EPixelFormat::SRGBA8_UNORM,
			.PresentationPolicy = GetPresentationPolicyOverride().value_or(Window->GetViewportPresentationPolicy())};
		if (!CreateInfo.PresentationTarget.IsValid()) return false;
		auto Info = std::make_unique<FMonaViewportInfo>();
		DURIN_PROFILE_CPU_ZONE_NAMED("Mona.CreateViewport");
		uint64 CreateUs = 0;
		FScopedMicrosecondTimer Timer(CreateUs);
		ExecuteViewportOperation([&] {
			Info->ViewportRHI = GDynamicRHI->RHICreateViewport(CreateInfo);
		});
		Timer.Stop();
		if (!Info->ViewportRHI) return false;
		Info->bFullScreen = CreateInfo.bIsFullscreen;
		Info->PresentationPolicy = CreateInfo.PresentationPolicy;
		Info->SubmittedExtent = Extent;
		DURIN_TRACE("Viewport created window={} viewport={} extent={}x{} createUs={}", static_cast<void*>(Window.get()),
			static_cast<void*>(Info->ViewportRHI.GetReference()), Extent.x, Extent.y, CreateUs);
		WindowToViewportInfoMap.emplace(Window.get(), Info.get());
		Info.release();
		return true;
	}

	auto FMonaRHIRenderer::RequestResize(const std::shared_ptr<MWindow>& Window, uint32 Width, uint32 Height) -> void
	{
		if (Width == 0 || Height == 0)
		{
			return;
		}

		auto ViewportInfoIt = WindowToViewportInfoMap.find(Window.get());
		if (ViewportInfoIt != WindowToViewportInfoMap.end())
		{
			ViewportInfoIt->second->QueueResize(ViewportExtent({static_cast<float>(Width), static_cast<float>(Height)}));
		}
	}

	auto FMonaRHIRenderer::OnWindowDestroyed(const std::shared_ptr<MWindow>& Window) -> void
	{
		auto it = WindowToViewportInfoMap.find(Window.get());
		if (it != WindowToViewportInfoMap.end())
		{
			DURIN_TRACE("Viewport retired window={} viewport={}", static_cast<void*>(Window.get()),
				static_cast<void*>(it->second->ViewportRHI.GetReference()));
			ReleaseViewportInfo(it->second);
			WindowToViewportInfoMap.erase(Window.get());
		}
	}

	auto FMonaRHIRenderer::FinishWindowDestruction(size_t WindowCount) -> void
	{
		// Drain deferred RHI deletes and in-flight presents once for the entire hierarchy.
		uint64 FlushUs = 0;
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("Mona.DestroyWindows.FlushRenderingCommands");
			FScopedMicrosecondTimer Timer(FlushUs);
			FlushRenderingCommands();
		}
		DURIN_TRACE("Window retirement count={} flushUs={}", WindowCount, FlushUs);
	}

	auto FMonaRHIRenderer::IsWindowPresented(const MWindow& Window) const -> bool
	{
		const auto Found = WindowToViewportInfoMap.find(&Window);
		return Found != WindowToViewportInfoMap.end() && Found->second && Found->second->ViewportRHI
			&& Found->second->ViewportRHI->GetPresentationSerial() != 0;
	}

	auto FMonaRHIRenderer::IsOutputPresented(const MWindow& Window, const FViewportOutputReceipt& Receipt, uint64 Generation) const -> bool
	{
		const auto It = WindowToViewportInfoMap.find(&Window);
		return It != WindowToViewportInfoMap.end() && It->second
			&& Receipt.IsPresented(Generation, It->second->ViewportRHI.GetReference());
	}

	auto FMonaRHIRenderer::PrepareViewportForDraw(const MWindow& Window) -> TRefCountPtr<FRHIViewport>
	{
		const auto ViewportInfoIt = WindowToViewportInfoMap.find(&Window);
		if (ViewportInfoIt != WindowToViewportInfoMap.end())
		{
			FMonaViewportInfo* ViewportInfo = ViewportInfoIt->second;
			const auto Policy = GetPresentationPolicyOverride().value_or(Window.GetViewportPresentationPolicy());
			if (ViewportInfo->ViewportRHI && ViewportInfo->PresentationPolicy != Policy)
			{
				ViewportInfo->ViewportRHI->RequestPresentationPolicy(Policy);
				ViewportInfo->PresentationPolicy = Policy;
			}
			// A retained frame was batched against the window's framebuffer. Reshape
			// can refresh that cache before or without a platform resize notification.
			if (Window.IsRetainedSurface())
			{
				const auto Pixels = Window.GetViewportSize();
				if (Pixels.x <= 0 || Pixels.y <= 0) return {};
				ViewportInfo->QueueResize(ViewportExtent(Pixels));
			}
			if (const std::optional<FIntPoint> PendingExtent = ViewportInfo->TakePendingResize())
			{
				// Retire old draws before replacing their back buffer on the execution thread.
				uint64 FlushUs = 0;
				if (GRenderingThread)
				{
					DURIN_PROFILE_CPU_ZONE_NAMED("Mona.Resize.FlushRenderingCommands");
					FScopedMicrosecondTimer Timer(FlushUs);
					FlushRenderingCommands();
				}
				uint64 ResizeUs = 0;
				FScopedMicrosecondTimer ResizeTimer(ResizeUs);
				ExecuteViewportOperation([&] {
					GDynamicRHI->RHIResizeViewport(
						ViewportInfo->ViewportRHI.GetReference(),
						static_cast<uint32>(PendingExtent->x),
						static_cast<uint32>(PendingExtent->y),
						ViewportInfo->bFullScreen);
				});
				ResizeTimer.Stop();
				DURIN_TRACE("Viewport resize window={} viewport={} old={}x{} next={}x{} flushUs={} resizeUs={}",
					static_cast<const void*>(&Window), static_cast<void*>(ViewportInfo->ViewportRHI.GetReference()),
					ViewportInfo->SubmittedExtent.x, ViewportInfo->SubmittedExtent.y, PendingExtent->x, PendingExtent->y, FlushUs, ResizeUs);
				ViewportInfo->SubmittedExtent = *PendingExtent;
			}
			return ViewportInfo->ViewportRHI;
		}
		return nullptr;
	}

	auto FMonaRHIRenderer::GetViewportPresentMode(const MWindow& Window) const -> EViewportPresentMode
	{
		const auto It = WindowToViewportInfoMap.find(&Window);
		return It != WindowToViewportInfoMap.end() && It->second->ViewportRHI
			? It->second->ViewportRHI->GetPresentMode() : EViewportPresentMode::Unavailable;
	}

} // namespace Durin::Mona
