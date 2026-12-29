#include "Rendering/MonaRHIRenderer.h"
#include "Rendering/MonaRHIResource.h"
#include "Rendering/MonaRHIRenderingPolicy.h"
#include "Rendering/MonaSurfaceSubmission.h"
#include "Rendering/ViewportDisplaySource.h"

#include "DynamicRHI.h"
#include "Misc/Time.h"
#include "Profiling/Profiling.h"
#include "CoreGlobals.h"
#include "RenderResource.h"
#include "RHICommandList.h"
#include "RenderingThread.h"
#include "Widgets/MWindow.h"

namespace Durin::Mona
{
	constexpr int32 MIN_VIEWPORT_SIZE = 8;

	// Like FSlateViewportInfo, the target is created synchronously before
	// registration. Only the render thread tears down the published RHI state.
	struct FMonaViewportInfo final : FRenderResource
	{
		FMonaViewportInfo(FViewportRHIRef Target, FIntPoint Extent, bool bInFullscreen, EViewportPresentationPolicy Policy)
			: ViewportRHI(std::move(Target)), Resize{.SubmittedExtent = Extent}, bFullScreen(bInFullscreen), PresentationPolicy(Policy) {}

		auto GetFriendlyName() const -> std::string override { return "FMonaViewportInfo"; }

		auto ReleaseRHI() -> void override
		{
			Buffers.reset();
			FRHICommandListImmediate::Get().QueueViewportRelease(std::move(ViewportRHI));
		}

		FViewportRHIRef ViewportRHI;
		std::shared_ptr<FSurfaceBuffers> Buffers;
		FMonaViewportResizeState Resize;
		bool bFullScreen;
		EViewportPresentationPolicy PresentationPolicy;
	};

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
	}

	FMonaRHIRenderer::~FMonaRHIRenderer() = default;

	auto FMonaRHIRenderer::RegisterViewport(const MWindow& Window, FViewportRHIRef Target, FIntPoint Extent,
		bool bFullscreen, EViewportPresentationPolicy Policy) -> FMonaViewportResizeState&
	{
		require(Target && !HasViewport(Window));
		auto Info = CreateRenderResource<FMonaViewportInfo>(std::move(Target), Extent, bFullscreen, Policy);
		// Synthetic presentation targets can be queried without a running render thread.
		if (IsRenderingThreadRunning()) Info->BeginInit_GameThread();
		return WindowToViewportInfoMap.emplace(&Window, std::move(Info)).first->second->Resize;
	}

	auto FMonaRHIRenderer::GetViewportResource(const MWindow& Window) -> FMonaResourceHandle
	{
		return MakeMonaResource(PrepareViewportForDraw(Window).GetReference());
	}

	auto FMonaRHIRenderer::FlushCommands() -> void
	{
		if (IsRenderingThreadRunning())
		{
			FRenderCommandFence Fence;
			Fence.BeginFence(ERenderCommandFenceMode::RHIThread);
			Fence.Wait();
		}
	}

	auto FMonaRHIRenderer::CreateSurfaceViewport(const std::shared_ptr<MWindow>& Window) -> bool
	{
		// A scene or immediate viewport cannot be converted into a retained target.
		if (!Window) return false;
		if (auto It = WindowToViewportInfoMap.find(Window.get()); It != WindowToViewportInfoMap.end())
			return It->second->Buffers != nullptr;
		if (!CreateViewport(Window)) return false;
		if (!SurfaceResources) SurfaceResources = CreateSurfaceResources(Prepare);
		if (!SurfaceResources)
		{
			OnWindowDestroyed(Window);
			// A failed setup can be retried on the same native window immediately.
			FinishWindowDestruction(1);
			return false;
		}
		WindowToViewportInfoMap.at(Window.get())->Buffers = std::make_shared<FSurfaceBuffers>();
		return true;
	}

	auto FMonaRHIRenderer::DrawWindows(std::span<FMonaWindowDraw> Draws) -> void
	{
		for (auto& [Window, Submission] : Draws)
		{
			const auto It = WindowToViewportInfoMap.find(Window.get());
			if (It == WindowToViewportInfoMap.end() || !It->second->Buffers) continue;
			if (auto Target = PrepareViewportForDraw(*Window, *It->second))
				SubmitSurface(SurfaceResources, It->second->Buffers, Target, std::move(Submission));
		}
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
		if (!CreateInfo.PresentationTarget.IsValid() || !IsRenderingThreadRunning()) return false;
		FViewportRHIRef Target;
		DURIN_PROFILE_CPU_ZONE_NAMED("Mona.CreateViewport");
		uint64 CreateUs = 0;
		FScopedMicrosecondTimer Timer(CreateUs);
		ExecuteViewportOperation([&] {
			Target = GDynamicRHI->RHICreateViewport(CreateInfo);
		});
		Timer.Stop();
		if (!Target) return false;
		DURIN_TRACE("Viewport created window={} viewport={} extent={}x{} createUs={}", static_cast<void*>(Window.get()),
			static_cast<void*>(Target.GetReference()), Extent.x, Extent.y, CreateUs);
		RegisterViewport(*Window, std::move(Target), Extent, CreateInfo.bIsFullscreen, CreateInfo.PresentationPolicy);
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
			ViewportInfoIt->second->Resize.QueueResize(ViewportExtent({static_cast<float>(Width), static_cast<float>(Height)}));
		}
	}

	auto FMonaRHIRenderer::OnWindowDestroyed(const std::shared_ptr<MWindow>& Window) -> void
	{
		auto it = WindowToViewportInfoMap.find(Window.get());
		if (it != WindowToViewportInfoMap.end())
		{
			DURIN_TRACE("Viewport retired window={} viewport={}", static_cast<void*>(Window.get()),
				static_cast<void*>(it->second->ViewportRHI.GetReference()));
			WindowToViewportInfoMap.erase(it);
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
			&& It->second->ViewportRHI && Receipt.IsPresented(Generation, It->second->ViewportRHI->GetPresentationIdentity());
	}

	auto FMonaRHIRenderer::PrepareViewportForDraw(const MWindow& Window) -> TRefCountPtr<FRHIViewport>
	{
		const auto It = WindowToViewportInfoMap.find(&Window);
		if (It == WindowToViewportInfoMap.end()) return {};
		return PrepareViewportForDraw(Window, *It->second);
	}

	auto FMonaRHIRenderer::PrepareViewportForDraw(const MWindow& Window, FMonaViewportInfo& Info) -> TRefCountPtr<FRHIViewport>
	{
		const auto Policy = GetPresentationPolicyOverride().value_or(Window.GetViewportPresentationPolicy());
		if (Info.ViewportRHI && Info.PresentationPolicy != Policy)
		{
			Info.ViewportRHI->RequestPresentationPolicy(Policy);
			Info.PresentationPolicy = Policy;
		}
		// A retained frame was batched against the window's framebuffer. Reshape
		// can refresh that cache before or without a platform resize notification.
		if (Info.Buffers || Window.IsRetainedSurface())
		{
			const auto Pixels = Window.GetViewportSize();
			if (Pixels.x <= 0 || Pixels.y <= 0) return {};
			Info.Resize.QueueResize(ViewportExtent(Pixels));
		}
		if (const std::optional<FIntPoint> PendingExtent = Info.Resize.TakePendingResize())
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
					Info.ViewportRHI.GetReference(),
					static_cast<uint32>(PendingExtent->x),
					static_cast<uint32>(PendingExtent->y),
					Info.bFullScreen);
			});
			ResizeTimer.Stop();
			DURIN_TRACE("Viewport resize window={} viewport={} old={}x{} next={}x{} flushUs={} resizeUs={}",
				static_cast<const void*>(&Window), static_cast<void*>(Info.ViewportRHI.GetReference()),
				Info.Resize.SubmittedExtent.x, Info.Resize.SubmittedExtent.y, PendingExtent->x, PendingExtent->y, FlushUs, ResizeUs);
			Info.Resize.SubmittedExtent = *PendingExtent;
		}
		return Info.ViewportRHI;
	}

	auto FMonaRHIRenderer::GetViewportPresentMode(const MWindow& Window) const -> EViewportPresentMode
	{
		const auto It = WindowToViewportInfoMap.find(&Window);
		return It != WindowToViewportInfoMap.end() && It->second->ViewportRHI
			? It->second->ViewportRHI->GetPresentMode() : EViewportPresentMode::Unavailable;
	}

} // namespace Durin::Mona
