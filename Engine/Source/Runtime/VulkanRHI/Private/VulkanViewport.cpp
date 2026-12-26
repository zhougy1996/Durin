#include "Backend/RHIValidation.h"
#include "VulkanViewport.h"

#include "VulkanSubmission.h"

#include "RHICommandList.h"
#include "VulkanCommon.h"
#include "VulkanDynamicRHI.h"
#include "VulkanDevice.h"
#include "VulkanGenericPlatform.h"
#include "VulkanView.h"
#include "VulkanContext.h"
#include "VulkanSwapchain.h"
#include "VulkanQueue.h"
#include "VulkanRHIPrivate.h"
#include "Threading/RunnableThread.h"
#include "Tasks/Task.h"
#include "RenderingThread.h"
#include "Profiling/Profiling.h"
#include "Misc/Time.h"

namespace Durin::VulkanRHI
{
	namespace
	{
		// Match the synchronous viewport boundary without draining unrelated work
		// queued after this command. The operation owns any RHI prefix submission.
		template<class FOperation>
		auto RunViewportCommandAndWait(FOperation Operation) -> void
		{
			requiref(GRenderingThread, "Viewport operations require a running rendering thread.");
			Tasks::FTaskEvent Completed("VulkanViewportCommand");
			std::exception_ptr Failure;
			ENQUEUE_RENDER_COMMAND(VulkanViewportCommand)(
				[Operation = std::move(Operation), Completed, &Failure](FRHICommandListImmediate& Commands) mutable {
					try { Operation(Commands); }
					catch (...) { Failure = std::current_exception(); }
					Completed.Trigger();
				});
			require(Completed.Wait());
			if (Failure) std::rethrow_exception(Failure);
		}

		auto ToRHISwapchainPixelFormat(vk::Format Format) -> EPixelFormat
		{
			switch (Format)
			{
			case vk::Format::eR8G8B8A8Unorm: return EPixelFormat::RGBA8_UNORM;
			case vk::Format::eB8G8R8A8Unorm: return EPixelFormat::BGRA8_UNORM;
			case vk::Format::eR8G8B8A8Srgb: return EPixelFormat::SRGBA8_UNORM;
			case vk::Format::eB8G8R8A8Srgb: return EPixelFormat::SBGRA8_UNORM;
			default:
				checkf(false, "Vulkan selected an unsupported swapchain format.");
				return EPixelFormat::Unknown;
			}
		}
	}

	FVulkanBackBuffer::FVulkanBackBuffer(FVulkanDevice& InDevice, FVulkanViewport* InViewport)
		: FVulkanTexture(InDevice, nullptr)
		, Viewport(InViewport)
		, RenderingBackBuffer(InViewport->RenderingBackBuffer)
	{
		CheckRHIExecutionThread();
		const vk::Extent2D Extent = Viewport->GetSwapchain()->GetExtent();
		SizeX = Extent.width;
		SizeY = Extent.height;
		Format = Viewport->GetSwapchainImageFormat();
		PixelFormat = ToRHISwapchainPixelFormat(Format);
		NumSamples = 1;
	}

	auto FVulkanBackBuffer::ReleaseViewport() -> void
	{
		InvalidateSwapchain();
		Viewport = nullptr;
	}

	auto FVulkanBackBuffer::InvalidateSwapchain() -> void
	{
		CheckRHIExecutionThread();
		AcquiredView = nullptr;
		if (!GetBoundRenderingBackBuffer(*this))
		{
			std::swap(StateTracker, RenderingBackBuffer->GetStateTracker());
			SwapAccess(*RenderingBackBuffer);
			SetExternalImage(RenderingBackBuffer->Image);
		}
	}

	auto FVulkanBackBuffer::OnGetBackBufferImage(
		FVulkanCommandListContext& Context) -> bool
	{
		CheckRHIExecutionThread();
		if (!Viewport) return false;
		if (Viewport->AcquiredBackBufferIndex >= 0 && Viewport->RHIBackBuffer.GetReference() == this)
			return true;
		AcquiredView = Viewport->AcquireBackBufferImage(*this);
		if (!AcquiredView)
		{
			InvalidateSwapchain();
			return false;
		}
		if (GetBoundRenderingBackBuffer(*this))
		{
			// A cached framebuffer may reference the fallback image through this wrapper.
			Device.NotifyDeleted_Image(Image);
			std::swap(StateTracker, RenderingBackBuffer->GetStateTracker());
			SwapAccess(*RenderingBackBuffer);
		}
		SetExternalImage(AcquiredView->Image);
		SetTrackedAccess({AcquiredView->PresentedAccess, ERHIPipeline::Graphics});
#if ENABLE_RHI_VALIDATION
		// Each swapchain image owns a separate generation. Detached lists
		// keep the previous state alive through both rotation and recreation.
		if (RHIValidation::IsEnabled())
		{
			auto& Generation = AcquiredView->ValidationGeneration;
			if (!Generation) Generation = std::make_shared<RHIValidation::FTextureState>(1, 1, ERHITextureAspect::Color);
			ValidationState.Store(Generation);
		}
#endif
		if (Viewport->AcquiredSemaphore != nullptr)
		{
			// The acquire lambda retires after translation. Its semaphore belongs to
			// the viewport, and the selected back buffer can change before completion.
			using FAcquireOwners = std::pair<TRefCountPtr<FVulkanViewport>, TRefCountPtr<FVulkanBackBuffer>>;
			Context.AddWaitSemaphore(vk::PipelineStageFlagBits::eColorAttachmentOutput, Viewport->AcquiredSemaphore);
			Context.RetainAllocation(std::make_shared<FAcquireOwners>(Viewport, this));
		}
		return true;
	}

	auto FVulkanBackBuffer::GetCurrentAttachmentView() const -> vk::ImageView
	{
		CheckRHIExecutionThread();
		if (GetBoundRenderingBackBuffer(*this)) return RenderingBackBuffer->GetDefaultAttachmentView();
		check(AcquiredView && AcquiredView->Image == Image);
		return AcquiredView->ImageView;
	}

	auto FVulkanBackBuffer::ResolveView(const FRHITextureViewDesc& Desc) -> FShaderResourceViewRHIRef
	{
		CheckRHIExecutionThread();
		require(Desc == MakeDefaultTextureViewDesc(*this, ERHITextureViewUsage::Sampled));
		if (GetBoundRenderingBackBuffer(*this))
		{
			return new TVulkanShaderView<FRHIShaderResourceView>(Device, this, RenderingBackBuffer->GetDefaultView());
		}
		check(AcquiredView);
		auto& Acquired = *AcquiredView;
		check(Acquired.Image == Image);
		auto& View = Acquired.SampledView;
		if (!View) View = new TVulkanShaderView<FRHIShaderResourceView>(Device, this, Acquired.ImageView);
		return View;
	}

	auto FVulkanBackBuffer::CommitPresentedImageState() -> void
	{
		check(Image);
		const ERHIAccess Access = GetTrackedAccess().Access;
		checkf(Access == ERHIAccess::Present,
			"Swapchain presentation requires the acquired image to be in Present state.");
		check(AcquiredView && AcquiredView->Image == Image);
		AcquiredView->PresentedAccess = Access;
	}

	FVulkanViewport::FVulkanViewport(FVulkanDevice& InDevice,
		void* InWindowHandle, uint32 InSizeX, uint32 InSizeY,
		bool bInIsFullScreen, EPixelFormat InPreferredPixelFormat,
		EViewportPresentationPolicy InPresentationPolicy)
		: Device(InDevice)
		, SizeX(InSizeX)
		, SizeY(InSizeY)
		, bIsFullScreen(bInIsFullScreen)
	 	, PixelFormat(InPreferredPixelFormat)
		, PresentationPolicy(InPresentationPolicy)
		, RequestedPresentationPolicy(InPresentationPolicy)
	{
		CheckRHIExecutionThread();
		DURIN_PROFILE_CPU_ZONE_NAMED("VulkanViewport.Create");
		uint64 SurfaceUs = 0;
		{
			FScopedMicrosecondTimer Timer(SurfaceUs);
			Surface = FVulkanGenericPlatform::CreateSurface(
				InWindowHandle, FVulkanDynamicRHI::Get().RHIGetVkInstance());
		}
		if (!Surface) throw std::runtime_error("Vulkan window surface creation failed.");
		try
		{
			Device.GetRHI().GetDebugUtils().NameObjectLazy(Surface,
				[&] { return Device.GetRHI().GetDebugUtils().MakeInternalName("Surface"); });
			bSwapchainNeedsRecreate = true;
			bSwapchainRetryEligible = true;
			uint64 SwapchainUs = 0;
			{
				FScopedMicrosecondTimer Timer(SwapchainUs);
				PrepareSwapchain();
			}
			DURIN_TRACE("Viewport initialized viewport={} surfaceUs={} swapchainUs={} ready={}",
				static_cast<void*>(static_cast<FRHIViewport*>(this)), SurfaceUs, SwapchainUs, Swapchain != nullptr);
			if (!Swapchain && !bSwapchainRetryEligible)
				throw std::runtime_error("Vulkan could not allocate the initial swapchain.");
		}
		catch (...)
		{
			if (Surface)
			{
				FVulkanDynamicRHI::Get().RHIGetVkInstance().destroySurfaceKHR(Surface);
				Surface = VK_NULL_HANDLE;
			}
			throw;
		}
	}

	FVulkanViewport::~FVulkanViewport()
	{
		ReleasePresentationTarget();
	}

	auto FVulkanViewport::ReleasePresentationTarget() -> void
	{
		CheckRHIExecutionThread();
		if (!Surface) return;
		DURIN_PROFILE_CPU_ZONE_NAMED("VulkanViewport.Destroy");
		uint64 WaitUs = 0;
		{
			FScopedMicrosecondTimer Timer(WaitUs);
			WaitForSwapchainIdle();
		}
		uint64 ReleaseUs = 0;
		{
			FScopedMicrosecondTimer Timer(ReleaseUs);
			DestroySwapchain();
			{
				std::lock_guard Lock(BackBufferMutex);
				RHIBackBuffer = nullptr;
			}
			RenderingBackBuffer = nullptr;
			FVulkanDynamicRHI::Get().RHIGetVkInstance().destroySurfaceKHR(Surface);
			Surface = VK_NULL_HANDLE;
		}
		DURIN_TRACE("Viewport destroyed viewport={} waitIdleUs={} releaseUs={} maintenance1={}",
			static_cast<void*>(static_cast<FRHIViewport*>(this)), WaitUs, ReleaseUs, Device.SupportsSwapchainMaintenance1());
	}

	auto FVulkanViewport::Resize(
		FRHICommandListImmediate& RHICmdList,
		uint32 InSizeX,
		uint32 InSizeY,
		bool bInIsFullScreen) -> void
	{
		check(IsInRenderingThread());
		const bool bFullscreenChanged = bIsFullScreen != bInIsFullScreen;
		RHICmdList.GetExecutor().ExecuteSynchronousOperation(true,
			[this, InSizeX, InSizeY, bInIsFullScreen, bFullscreenChanged]() {
				CheckRHIExecutionThread();
				bIsFullScreen = bInIsFullScreen;
				RequestResize(InSizeX, InSizeY);
				bSwapchainNeedsRecreate |= bFullscreenChanged;
				PrepareSwapchain();
			});
	}

	auto FVulkanViewport::BeginDrawing() -> void
	{
		CheckRHIExecutionThread();
		const auto RequestedPolicy = RequestedPresentationPolicy.load(std::memory_order_relaxed);
		if (PresentationPolicy != RequestedPolicy)
		{
			PresentationPolicy = RequestedPolicy;
			MarkSwapchainNeedsRecreate();
		}
		PrepareSwapchain();
	}

	auto FVulkanViewport::RequestResize(uint32 InSizeX, uint32 InSizeY) -> void
	{
		CheckRHIExecutionThread();
		if (InSizeX == 0 || InSizeY == 0)
		{
			return;
		}

		if (SizeX == InSizeX && SizeY == InSizeY && !bHasPendingResize)
		{
			return;
		}

		PendingSizeX = InSizeX;
		PendingSizeY = InSizeY;
		bHasPendingResize = true;
		bSwapchainNeedsRecreate = true;
		bSwapchainRetryEligible = true;
	}

	auto FVulkanViewport::PrepareSwapchain() -> void
	{
		CheckRHIExecutionThread();
		if (!Surface) return;
		if (Swapchain != nullptr && Swapchain->NeedsRecreate() && !bSwapchainNeedsRecreate)
		{
			bSwapchainNeedsRecreate = true;
			bSwapchainRetryEligible = true;
		}

		if (!bSwapchainNeedsRecreate || !bSwapchainRetryEligible)
		{
			return;
		}

		const uint32 TargetSizeX = bHasPendingResize ? PendingSizeX : SizeX;
		const uint32 TargetSizeY = bHasPendingResize ? PendingSizeY : SizeY;
		if (TargetSizeX == 0 || TargetSizeY == 0)
		{
			return;
		}

		bSwapchainRetryEligible = false;
		if (TryCreateSwapchain(TargetSizeX, TargetSizeY))
		{
			PendingSizeX = 0;
			PendingSizeY = 0;
			bHasPendingResize = false;
			bSwapchainNeedsRecreate = false;
		}
	}

	auto FVulkanViewport::MarkSwapchainNeedsRecreate() -> void
	{
		CheckRHIExecutionThread();
		bSwapchainNeedsRecreate = true;
		bSwapchainRetryEligible = true;
	}

	auto FVulkanViewport::RecreateSwapchain() -> void
	{
		CheckRHIExecutionThread();
		bSwapchainNeedsRecreate = true;
		bSwapchainRetryEligible = true;
		PrepareSwapchain();
	}

	auto FVulkanViewport::AcquireBackBufferImage(FVulkanBackBuffer& Target) -> FVulkanView*
	{
		CheckRHIExecutionThread();
		if (Swapchain == nullptr || RHIBackBuffer.GetReference() != &Target)
		{
			return nullptr;
		}
		AcquiredBackBufferIndex = static_cast<int32>(
			Swapchain->AcquireImageIndex(&AcquiredSemaphore));
		if (AcquiredBackBufferIndex < 0 && Swapchain->NeedsRecreate())
		{
			MarkSwapchainNeedsRecreate();
			PrepareSwapchain();
			if (bSwapchainNeedsRecreate || Swapchain == nullptr || RHIBackBuffer.GetReference() != &Target)
			{
				return nullptr;
			}
			AcquiredBackBufferIndex = static_cast<int32>(
				Swapchain->AcquireImageIndex(&AcquiredSemaphore));
		}
		if (AcquiredBackBufferIndex < 0
			|| AcquiredBackBufferIndex >= static_cast<int32>(TextureViews.size()))
		{
			AcquiredBackBufferIndex = -1;
			AcquiredSemaphore = nullptr;
			return nullptr;
		}
		return &TextureViews[AcquiredBackBufferIndex];
	}

	auto FVulkanViewport::GetBackBuffer(FRHICommandListImmediate& InRHICmdList) -> TRefCountPtr<FRHITexture>
	{
		check(IsInRenderingThread());
		TRefCountPtr<FVulkanBackBuffer> BackBuffer;
		{
			std::lock_guard Lock(BackBufferMutex);
			BackBuffer = RHIBackBuffer;
		}
		if (BackBuffer)
		{
			InRHICmdList.EnqueueLambda(FRHICommandListBase::EThreadFence::Enabled, [Viewport = TRefCountPtr<FVulkanViewport>(this), BackBuffer] {
				BackBuffer->OnGetBackBufferImage(*Viewport->Device.GetImmediateContext());
			}, 0);
		}
		return BackBuffer;
	}

	auto FVulkanViewport::PreparePresent(FVulkanCommandListContext& InContext) -> bool
	{
		CheckRHIExecutionThread();
		if (AcquiredBackBufferIndex < 0 || AcquiredBackBufferIndex >= static_cast<int32>(FrameResources.size()))
		{
			return false;
		}

		FVulkanViewportFrameResources& FrameResource = FrameResources[AcquiredBackBufferIndex];
		check(RHIBackBuffer);
		{
			DURIN_PROFILE_CPU_ZONE_NAMED("VulkanViewport.Present.CommitImageState");
			RHIBackBuffer->CommitPresentedImageState();
		}
		WaitForFrameResource(FrameResource);
		FVulkanSemaphore* RenderingDoneSemaphore = FrameResource.RenderingDoneSemaphore;
		check(RenderingDoneSemaphore != nullptr);
		InContext.AddSignalSemaphore(RenderingDoneSemaphore);
		return true;
	}

	auto FVulkanViewport::Present() -> bool
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("VulkanViewport.Present");
		CheckRHIExecutionThread();
		if (AcquiredBackBufferIndex < 0 || AcquiredBackBufferIndex >= static_cast<int32>(FrameResources.size())) return false;
		auto& FrameResource = FrameResources[AcquiredBackBufferIndex];
		auto* RenderingDoneSemaphore = FrameResource.RenderingDoneSemaphore;
		const bool bTrackPresent = Device.SupportsSwapchainMaintenance1();
		const FVulkanPresentOutcome PresentOutcome =
			Swapchain->Present(RenderingDoneSemaphore, bTrackPresent ? FrameResource.PresentFence : VK_NULL_HANDLE);
		if (bTrackPresent)
		{
			FrameResource.State = PresentOutcome.bQueueOperationsEnqueued
				? EVulkanPresentResourceState::PresentPending
				: EVulkanPresentResourceState::Retired;
		}
		const bool bNeedsRecreate = Swapchain->NeedsRecreate();
		if (!PresentOutcome.bPresented || bNeedsRecreate)
		{
			MarkSwapchainNeedsRecreate();
		}
		AcquiredBackBufferIndex = -1;
		AcquiredSemaphore = nullptr;
		if (PresentOutcome.bPresented)
		{
			RecordSuccessfulPresentation();
			if (Profiling::RecordEditorShellFirstPresent()) DURIN_PROFILE_STARTUP_FIRST_PRESENT();
		}
		return PresentOutcome.bPresented;
	}

	auto FVulkanViewport::GetFormat() const -> EPixelFormat
	{
		return PixelFormat;
	}

	auto FVulkanViewport::GetSwapchainImageFormat() const -> vk::Format
	{
		return Swapchain != nullptr ? Swapchain->GetFormat() : vk::Format::eUndefined;
	}

	auto FVulkanViewport::TryCreateSwapchain(uint32 TargetSizeX, uint32 TargetSizeY) -> bool
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("VulkanViewport.TryCreateSwapchain");
		CheckRHIExecutionThread();
#if !DURIN_BUILD_SHIPPING
		const auto Started = FTime::Seconds();
		const auto Reason = bHasPendingResize ? "resize" : Swapchain && Swapchain->NeedsRecreate()
			? "invalidated" : SwapchainGeneration ? "explicit-or-policy" : "initial";
		const auto PreviousSizeX = SizeX;
		const auto PreviousSizeY = SizeY;
#endif
		WaitForSwapchainIdle();
#if !DURIN_BUILD_SHIPPING
		const auto WaitMs = (FTime::Seconds() - Started) * 1000;
#endif
		AcquiredBackBufferIndex = -1;
		AcquiredSemaphore = nullptr;

		std::unique_ptr<FVulkanSwapchain> CandidateSwapchain;
		std::vector<FVulkanView> CandidateViews;
		std::vector<FVulkanViewportFrameResources> CandidateFrameResources;
		bool bNativeSwapchainCreated = false;

		auto DestroyCandidateResources = [&]() {
			DestroyFrameResources(CandidateFrameResources);
			for (const FVulkanView& View : CandidateViews)
			{
				Device.GetHandle().destroyImageView(View.ImageView);
			}
			CandidateViews.clear();
			CandidateSwapchain.reset();
			// A successful native replacement has already retired the old handle.
			if (bNativeSwapchainCreated) DestroySwapchain();
		};

		try
		{
			const vk::SwapchainKHR OldSwapchain = Swapchain != nullptr
				? Swapchain->GetHandle()
				: VK_NULL_HANDLE;
			CandidateSwapchain = std::make_unique<FVulkanSwapchain>(
				Device, Surface, TargetSizeX, TargetSizeY, bIsFullScreen,
				PresentationPolicy, OldSwapchain, bNativeSwapchainCreated);
			CandidateSwapchain->InitializeSynchronizationResources();
			const auto& CandidateImages = CandidateSwapchain->GetImages();
			for (uint32 ImageIndex = 0; ImageIndex < CandidateImages.size(); ++ImageIndex)
			{
				Device.GetRHI().GetDebugUtils().NameObjectLazy(CandidateImages[ImageIndex],
					[&] { return std::format("Durin.SwapchainImage.{}", ImageIndex); });
			}

			vk::ImageViewCreateInfo ImageViewCreateInfo;
			ImageViewCreateInfo.setViewType(vk::ImageViewType::e2D);
			ImageViewCreateInfo.setFormat(CandidateSwapchain->GetFormat());
			ImageViewCreateInfo.setComponents({vk::ComponentSwizzle::eR, vk::ComponentSwizzle::eG, vk::ComponentSwizzle::eB, vk::ComponentSwizzle::eA});
			ImageViewCreateInfo.setSubresourceRange({vk::ImageAspectFlagBits::eColor, 0, 1, 0, 1});
			for (uint32 ImageIndex = 0; ImageIndex < CandidateImages.size(); ++ImageIndex)
			{
				const vk::Image Image = CandidateImages[ImageIndex];
				ImageViewCreateInfo.setImage(Image);
				CandidateViews.emplace_back(Image, Device.GetHandle().createImageView(ImageViewCreateInfo));
				Device.GetRHI().GetDebugUtils().NameObjectLazy(CandidateViews.back().ImageView,
					[&] { return std::format("Durin.SwapchainImageView.{}", ImageIndex); });
			}

			CandidateFrameResources.resize(CandidateImages.size());
			for (FVulkanViewportFrameResources& FrameResource : CandidateFrameResources)
			{
				FrameResource.RenderingDoneSemaphore = new FVulkanSemaphore(Device);
				if (Device.SupportsSwapchainMaintenance1())
				{
					FrameResource.PresentFence = Device.GetHandle().createFence(vk::FenceCreateInfo());
					Device.GetRHI().GetDebugUtils().NameObjectLazy(FrameResource.PresentFence,
						[&] { return Device.GetRHI().GetDebugUtils().MakeInternalName("PresentFence"); });
				}
			}
		}
		catch (const vk::SystemError& Error)
		{
			DestroyCandidateResources();
			const vk::Result Result = static_cast<vk::Result>(Error.code().value());
			if (Result == vk::Result::eErrorDeviceLost
				|| Result == vk::Result::eErrorSurfaceLostKHR
				|| (Result != vk::Result::eErrorOutOfHostMemory
					&& Result != vk::Result::eErrorOutOfDeviceMemory
					&& Result != vk::Result::eErrorOutOfDateKHR))
			{
				throw;
			}
			if (Result == vk::Result::eErrorOutOfDateKHR)
				bSwapchainRetryEligible = true;
			if (!bSwapchainFailureReported)
			{
				DURIN_ERROR("Failed to build Vulkan viewport output candidate: result={}, extent={}x{}, policy={}, nativeSwapchainCreated={}, error={}",
					vk::to_string(Result), TargetSizeX, TargetSizeY,
					PresentationPolicy == EViewportPresentationPolicy::BestEffort ? "BestEffort"
						: PresentationPolicy == EViewportPresentationPolicy::Unsynchronized ? "Unsynchronized" : "FramePaced",
					bNativeSwapchainCreated, Error.what());
				bSwapchainFailureReported = true;
			}
			return false;
		}
		catch (...)
		{
			DestroyCandidateResources();
			throw;
		}

		DestroySwapchain();
		Swapchain = CandidateSwapchain.release();
		switch (Swapchain->GetPresentMode())
		{
		case vk::PresentModeKHR::eImmediate: PublishedPresentMode.store(EViewportPresentMode::Immediate, std::memory_order_relaxed); break;
		case vk::PresentModeKHR::eMailbox: PublishedPresentMode.store(EViewportPresentMode::Mailbox, std::memory_order_relaxed); break;
		default: PublishedPresentMode.store(EViewportPresentMode::Fifo, std::memory_order_relaxed); break;
		}
		TextureViews = std::move(CandidateViews);
		FrameResources = std::move(CandidateFrameResources);
		const vk::Extent2D SwapchainExtent = Swapchain->GetExtent();
		SizeX = SwapchainExtent.width;
		SizeY = SwapchainExtent.height;
		++SwapchainGeneration;
		DURIN_TRACE("Swapchain ready viewport={} swapchain={} generation={} reason={} old={}x{} request={}x{} extent={}x{} waitIdleMs={:.3f}",
			static_cast<void*>(static_cast<FRHIViewport*>(this)), static_cast<void*>(Swapchain), SwapchainGeneration, Reason,
			SwapchainGeneration == 1 ? 0u : PreviousSizeX, SwapchainGeneration == 1 ? 0u : PreviousSizeY,
			TargetSizeX, TargetSizeY, SizeX, SizeY, WaitMs);
		{
			// Direct rendering needs only a drawable attachment while the surface is unavailable.
			RenderingBackBuffer = MakeRefCount<FVulkanTexture>(Device, FRHITextureCreateDesc::Create2D(
				"RenderingBackBuffer", 1, 1, ToRHISwapchainPixelFormat(GetSwapchainImageFormat()))
				.SetFlags(ETextureCreateFlags::RenderTargetable | ETextureCreateFlags::ShaderResource));
			auto BackBuffer = MakeRefCount<FVulkanBackBuffer>(Device, this);
			std::lock_guard Lock(BackBufferMutex);
			RHIBackBuffer = std::move(BackBuffer);
		}
		if (bSwapchainFailureReported)
		{
			DURIN_DEBUG("Vulkan viewport output recovered: extent={}x{}.", SizeX, SizeY);
			bSwapchainFailureReported = false;
		}
		AcquiredBackBufferIndex = -1;
		return true;
	}

	auto FVulkanViewport::DestroySwapchain() -> void
	{
		if (RHIBackBuffer) RHIBackBuffer->ReleaseViewport();
		PublishedPresentMode.store(EViewportPresentMode::Unavailable, std::memory_order_relaxed);
		CheckRHIExecutionThread();
		for (const FVulkanView& View : TextureViews)
		{
			Device.GetHandle().destroyImageView(View.ImageView);
		}
		TextureViews.clear();
		DestroyFrameResources(FrameResources);
		if (Swapchain != nullptr)
		{
			for (const vk::Image Image : Swapchain->GetImages())
			{
				Device.NotifyDeleted_Image(Image);
			}

			delete Swapchain;
			Swapchain = nullptr;
		}

		AcquiredBackBufferIndex = -1;
		AcquiredSemaphore = nullptr;
	}

	auto FVulkanViewport::DestroyFrameResources(
		std::vector<FVulkanViewportFrameResources>& Resources) -> void
	{
		CheckRHIExecutionThread();
		for (FVulkanViewportFrameResources& FrameResource : Resources)
		{
			check(FrameResource.State != EVulkanPresentResourceState::PresentPending);
			if (FrameResource.RenderingDoneSemaphore)
			{
				FrameResource.RenderingDoneSemaphore->DestroyImmediately();
				delete FrameResource.RenderingDoneSemaphore;
			}
			if (FrameResource.PresentFence != VK_NULL_HANDLE)
			{
				Device.GetHandle().destroyFence(FrameResource.PresentFence);
				FrameResource.PresentFence = VK_NULL_HANDLE;
			}
		}
		Resources.clear();
	}

	auto FVulkanViewport::WaitForFrameResource(FVulkanViewportFrameResources& FrameResource) -> void
	{
		CheckRHIExecutionThread();
		if (FrameResource.State == EVulkanPresentResourceState::Available)
		{
			return;
		}
		check(FrameResource.State == EVulkanPresentResourceState::PresentPending);

		DURIN_PROFILE_CPU_ZONE_NAMED("Vulkan.Presentation.WaitPresentFence");
		const vk::Result Result = Device.GetHandle().waitForFences(FrameResource.PresentFence, vk::True, UINT64_MAX);
		check(Result == vk::Result::eSuccess);
		Device.GetHandle().resetFences(FrameResource.PresentFence);
		FrameResource.State = EVulkanPresentResourceState::Available;
	}

	auto FVulkanViewport::WaitForSwapchainIdle() -> void
	{
		CheckRHIExecutionThread();
		if (!Swapchain) return;
		DURIN_PROFILE_CPU_ZONE_NAMED("VulkanViewport.WaitForSwapchainIdle");

		// Presentation and graphics share the same physical queue.
		auto* Graphics = Device.GetGraphicsQueue();
		if (!Device.SupportsSwapchainMaintenance1())
		{
			Graphics->WaitForSubmission();
			Graphics->GetHandle().waitIdle();
			return;
		}

		// The graphics timeline alone does not cover presentation engine access.
		for (FVulkanViewportFrameResources& FrameResource : FrameResources)
		{
			if (FrameResource.State == EVulkanPresentResourceState::PresentPending)
			{
				WaitForFrameResource(FrameResource);
			}
		}

		// Also cover acquire waits and signals whose present was never queued.
		Graphics->WaitForAll();
	}

	auto FVulkanDynamicRHI::RHICreateViewport(
		const FRHIViewportCreateInfo& CreateInfo) -> TRefCountPtr<FRHIViewport>
	{
		check(IsInGameThread() || (!GRHIThread && IsInRHIExecutionThread()));
		if (!CreateInfo.PresentationTarget.IsValid()
			|| CreateInfo.SizeX == 0 || CreateInfo.SizeY == 0)
		{
			DURIN_ERROR("Cannot create a Vulkan viewport from an invalid presentation target or zero extent.");
			return {};
		}
		TRefCountPtr<FRHIViewport> Result;
		const auto Queued = FTime::Nanoseconds();
		auto Create = [this, CreateInfo, &Result, Queued] {
			[[maybe_unused]] const auto QueueUs = (FTime::Nanoseconds() - Queued) / 1000;
			try
			{
				Result = MakeRefCount<FVulkanViewport>(*Device, CreateInfo.PresentationTarget.GetNativeWindowHandle(),
					CreateInfo.SizeX, CreateInfo.SizeY, CreateInfo.bIsFullscreen, CreateInfo.PreferredPixelFormat,
					CreateInfo.PresentationPolicy);
				DURIN_TRACE("Viewport creation viewport={} queueUs={}", static_cast<void*>(Result.GetReference()), QueueUs);
			}
			catch (const vk::SystemError& Error)
			{
				const auto Status = static_cast<vk::Result>(Error.code().value());
				if (Status != vk::Result::eErrorSurfaceLostKHR
					&& Status != vk::Result::eErrorNativeWindowInUseKHR
					&& Status != vk::Result::eErrorInitializationFailed
					&& Status != vk::Result::eErrorFormatNotSupported)
					throw;
				DURIN_ERROR("Vulkan viewport rejected its presentation target: {}", Error.what());
			}
			catch (const std::runtime_error& Error)
			{
				DURIN_ERROR("Vulkan viewport creation failed: {}", Error.what());
			}
		};
		if (GRHIThread || IsInRHIExecutionThread())
		{
			GCommandListExecutor.ExecuteSynchronousOperation(false, std::move(Create));
			return Result;
		}
		RunViewportCommandAndWait([Create = std::move(Create)](FRHICommandListImmediate& Commands) mutable {
			Commands.GetExecutor().ExecuteSynchronousOperation(false, std::move(Create));
		});
		return Result;
	}

	auto FVulkanDynamicRHI::RHIResizeViewport(FRHIViewport* InViewport, uint32 InSizeX, uint32 InSizeY, bool bInIsFullscreen) -> void
	{
		check(IsInGameThread() || (!GRHIThread && IsInRHIExecutionThread()));
		if (InSizeX == 0 || InSizeY == 0)
		{
			return;
		}

		TRefCountPtr<FRHIViewport> Viewport = InViewport;
		if (!GRHIThread && IsInRHIExecutionThread())
		{
			static_cast<FVulkanViewport*>(InViewport)->Resize(
				FRHICommandListImmediate::Get(), InSizeX, InSizeY, bInIsFullscreen);
			return;
		}
		RunViewportCommandAndWait(
			[Viewport = std::move(Viewport), InSizeX, InSizeY,
			 bInIsFullscreen](FRHICommandListImmediate& RHICmdList)
			{
				auto* VulkanViewport = static_cast<FVulkanViewport*>(
					Viewport.GetReference());
				VulkanViewport->Resize(
					RHICmdList, InSizeX, InSizeY, bInIsFullscreen);
			});
	}

	auto FVulkanDynamicRHI::RHIGetViewportBackBuffer(FRHIViewport* ViewportRHI) -> TRefCountPtr<FRHITexture>
	{
		check(IsInRenderingThread());
		return ViewportRHI->GetBackBuffer(FRHICommandListImmediate::Get());
	}

}
