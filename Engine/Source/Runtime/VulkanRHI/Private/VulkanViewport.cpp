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

namespace Durin::VulkanRHI
{
	namespace
	{
		constexpr size_t MaxRetiredSwapchainGenerations = 3;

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
		, NativeWindowHandle(InWindowHandle)
	 	, PixelFormat(InPreferredPixelFormat)
		, PresentationPolicy(InPresentationPolicy)
		, RequestedPresentationPolicy(InPresentationPolicy)
	{
		CheckRHIExecutionThread();
		Surface = FVulkanGenericPlatform::CreateSurface(
			InWindowHandle, FVulkanDynamicRHI::Get().RHIGetVkInstance());
		if (!Surface) throw std::runtime_error("Vulkan window surface creation failed.");
		try
		{
			Device.GetRHI().GetDebugUtils().NameObjectLazy(Surface,
				[&] { return Device.GetRHI().GetDebugUtils().MakeInternalName("Surface"); });
			bSwapchainNeedsRecreate = true;
			bSwapchainRetryEligible = true;
			PrepareSwapchain();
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
		CheckRHIExecutionThread();
		WaitForSwapchainIdle();
		DestroySwapchain();
		CollectRetiredSwapchains(true);

		if (Surface != VK_NULL_HANDLE)
		{
			FVulkanDynamicRHI::Get().RHIGetVkInstance().destroySurfaceKHR(Surface);
			Surface = VK_NULL_HANDLE;
		}
	}

	auto FVulkanViewport::GetWindowHandle() -> void*
	{
		return NativeWindowHandle;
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
		CollectRetiredSwapchains(false);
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

	auto FVulkanViewport::Present(FVulkanQueue& InPresentQueue) -> bool
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("VulkanViewport.Present");
		CheckRHIExecutionThread();
		if (AcquiredBackBufferIndex < 0 || AcquiredBackBufferIndex >= static_cast<int32>(FrameResources.size())) return false;
		auto& FrameResource = FrameResources[AcquiredBackBufferIndex];
		auto* RenderingDoneSemaphore = FrameResource.RenderingDoneSemaphore;
		const bool bTrackPresent = Device.SupportsSwapchainMaintenance1();
		const FVulkanPresentOutcome PresentOutcome =
			Swapchain->Present(&InPresentQueue, RenderingDoneSemaphore, bTrackPresent ? FrameResource.PresentFence : VK_NULL_HANDLE);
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
		CollectRetiredSwapchains(false);
		const bool bDeferCurrentSwapchainDestruction =
			CanDeferCurrentSwapchainDestruction();
		if (!bDeferCurrentSwapchainDestruction)
		{
			WaitForSwapchainIdle();
		}
		else if (RetiredSwapchainGenerations.size()
			>= MaxRetiredSwapchainGenerations)
		{
			FVulkanRetiredSwapchainGeneration& OldestGeneration =
				RetiredSwapchainGenerations.front();
			check(IsRetiredSwapchainReady(OldestGeneration, true));
			DestroySwapchainGeneration(OldestGeneration);
			RetiredSwapchainGenerations.erase(
				RetiredSwapchainGenerations.begin());
		}
		AcquiredBackBufferIndex = -1;
		AcquiredSemaphore = nullptr;

		std::unique_ptr<FVulkanSwapchain> CandidateSwapchain;
		std::vector<vk::Image> CandidateImages;
		std::vector<FVulkanView> CandidateViews;
		std::vector<FVulkanViewportFrameResources> CandidateFrameResources;
		bool bNativeSwapchainCreated = false;

		auto DestroyCandidateResources = [&]() {
			for (FVulkanViewportFrameResources& FrameResource : CandidateFrameResources)
			{
				if (FrameResource.RenderingDoneSemaphore != nullptr)
				{
					FrameResource.RenderingDoneSemaphore->DestroyImmediately();
					delete FrameResource.RenderingDoneSemaphore;
					FrameResource.RenderingDoneSemaphore = nullptr;
				}
				if (FrameResource.PresentFence != VK_NULL_HANDLE)
				{
					Device.GetHandle().destroyFence(FrameResource.PresentFence);
					FrameResource.PresentFence = VK_NULL_HANDLE;
				}
			}
			CandidateFrameResources.clear();
			for (const FVulkanView& View : CandidateViews)
			{
				Device.GetHandle().destroyImageView(View.ImageView);
			}
			CandidateViews.clear();
			CandidateSwapchain.reset();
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
			CandidateImages = CandidateSwapchain->GetImages();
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
			if (bNativeSwapchainCreated)
			{
				WaitForSwapchainIdle();
				SetOutputUnavailable();
			}
			return false;
		}
		catch (...)
		{
			DestroyCandidateResources();
			if (bNativeSwapchainCreated)
			{
				WaitForSwapchainIdle();
				SetOutputUnavailable();
			}
			throw;
		}

		if (bDeferCurrentSwapchainDestruction)
		{
			RetireCurrentSwapchain();
		}
		else
		{
			DestroySwapchain();
		}
		Swapchain = CandidateSwapchain.release();
		switch (Swapchain->GetPresentMode())
		{
		case vk::PresentModeKHR::eImmediate: PublishedPresentMode.store(EViewportPresentMode::Immediate, std::memory_order_relaxed); break;
		case vk::PresentModeKHR::eMailbox: PublishedPresentMode.store(EViewportPresentMode::Mailbox, std::memory_order_relaxed); break;
		default: PublishedPresentMode.store(EViewportPresentMode::Fifo, std::memory_order_relaxed); break;
		}
		BackBufferImages = std::move(CandidateImages);
		TextureViews = std::move(CandidateViews);
		FrameResources = std::move(CandidateFrameResources);
		const vk::Extent2D SwapchainExtent = Swapchain->GetExtent();
		SizeX = SwapchainExtent.width;
		SizeY = SwapchainExtent.height;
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
		if (RHIBackBuffer) RHIBackBuffer->InvalidateSwapchain();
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
			const std::vector<vk::Image>& OldImages = Swapchain->GetImages();
			for (uint32 i = 0; i < OldImages.size(); ++i)
			{
				Device.NotifyDeleted_Image(OldImages[i]);
			}

			delete Swapchain;
			Swapchain = nullptr;
		}

		AcquiredBackBufferIndex = -1;
		AcquiredSemaphore = nullptr;
		BackBufferImages.clear();
	}

	auto FVulkanViewport::CanDeferCurrentSwapchainDestruction() const -> bool
	{
		if (Swapchain == nullptr || !Device.SupportsSwapchainMaintenance1()
			|| AcquiredBackBufferIndex >= 0 || AcquiredSemaphore != nullptr)
		{
			return false;
		}
		return std::ranges::none_of(FrameResources, [](const auto& Resource) {
			return Resource.State == EVulkanPresentResourceState::Retired;
		});
	}

	auto FVulkanViewport::RetireCurrentSwapchain() -> void
	{
		if (RHIBackBuffer) RHIBackBuffer->InvalidateSwapchain();
		check(Swapchain != nullptr);
		FVulkanRetiredSwapchainGeneration& Generation =
			RetiredSwapchainGenerations.emplace_back();
		Generation.Swapchain = std::exchange(Swapchain, nullptr);
		Generation.BackBufferImages = std::move(BackBufferImages);
		Generation.TextureViews = std::move(TextureViews);
		Generation.FrameResources = std::move(FrameResources);
	}

	auto FVulkanViewport::CollectRetiredSwapchains(
		const bool bWaitForCompletion) -> void
	{
		for (auto It = RetiredSwapchainGenerations.begin();
			It != RetiredSwapchainGenerations.end();)
		{
			if (!IsRetiredSwapchainReady(*It, bWaitForCompletion))
			{
				++It;
				continue;
			}
			DestroySwapchainGeneration(*It);
			It = RetiredSwapchainGenerations.erase(It);
		}
	}

	auto FVulkanViewport::IsRetiredSwapchainReady(
		FVulkanRetiredSwapchainGeneration& Generation,
		const bool bWaitForCompletion) -> bool
	{
		for (FVulkanViewportFrameResources& Resource : Generation.FrameResources)
		{
			check(Resource.State != EVulkanPresentResourceState::Retired);
			if (Resource.State != EVulkanPresentResourceState::PresentPending)
			{
				continue;
			}
			if (bWaitForCompletion)
			{
				WaitForFrameResource(Resource);
				continue;
			}
			const vk::Result FenceStatus =
				Device.GetHandle().getFenceStatus(Resource.PresentFence);
			if (FenceStatus == vk::Result::eNotReady)
			{
				return false;
			}
			check(FenceStatus == vk::Result::eSuccess);
			Resource.State = EVulkanPresentResourceState::Available;
		}
		return true;
	}

	auto FVulkanViewport::DestroySwapchainGeneration(
		FVulkanRetiredSwapchainGeneration& Generation) -> void
	{
		for (const FVulkanView& View : Generation.TextureViews)
		{
			Device.GetHandle().destroyImageView(View.ImageView);
		}
		Generation.TextureViews.clear();
		DestroyFrameResources(Generation.FrameResources);
		if (Generation.Swapchain != nullptr)
		{
			for (const vk::Image Image : Generation.BackBufferImages)
			{
				Device.NotifyDeleted_Image(Image);
			}
			delete Generation.Swapchain;
			Generation.Swapchain = nullptr;
		}
		Generation.BackBufferImages.clear();
	}

	auto FVulkanViewport::SetOutputUnavailable() -> void
	{
		CheckRHIExecutionThread();
		DestroySwapchain();
	}

	auto FVulkanViewport::DestroyFrameResources(
		std::vector<FVulkanViewportFrameResources>& Resources) -> void
	{
		CheckRHIExecutionThread();
		for (FVulkanViewportFrameResources& FrameResource : Resources)
		{
			check(FrameResource.State != EVulkanPresentResourceState::PresentPending);
			FrameResource.RenderingDoneSemaphore->DestroyImmediately();
			delete FrameResource.RenderingDoneSemaphore;
			FrameResource.RenderingDoneSemaphore = nullptr;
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
		Device.DrainSubmissions();
		if (!Device.SupportsSwapchainMaintenance1())
		{
			Device.GetGraphicsQueue()->GetHandle().waitIdle();
			if (Device.GetPresentQueue() != Device.GetGraphicsQueue())
			{
				Device.GetPresentQueue()->GetHandle().waitIdle();
			}
			return;
		}

		// Present fences cover both rendering-done semaphore consumption and the
		// presentation engine's access, so unrelated viewport work may continue.
		bool bHasRetiredResources = false;
		for (FVulkanViewportFrameResources& FrameResource : FrameResources)
		{
			if (FrameResource.State == EVulkanPresentResourceState::PresentPending)
			{
				WaitForFrameResource(FrameResource);
			}
			else if (FrameResource.State == EVulkanPresentResourceState::Retired)
			{
				bHasRetiredResources = true;
			}
		}

		// Present fences do not cover an acquire semaphore whose graphics wait was
		// submitted before the frame reached PresentPending. Resize can land in that
		// interval, so drain graphics work before destroying swapchain-owned acquire
		// semaphores. Swapchain recreation is rare and correctness owns this stall.
		Device.GetGraphicsQueue()->GetHandle().waitIdle();

		// A failed-to-enqueue present did not consume its rendering-done semaphore.
		// Drain the queues before destroying those resources during recreation.
		if (bHasRetiredResources)
		{
			if (Device.GetPresentQueue() != Device.GetGraphicsQueue())
			{
				Device.GetPresentQueue()->GetHandle().waitIdle();
			}
		}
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
		auto Create = [this, CreateInfo, &Result] {
			try
			{
				Result = MakeRefCount<FVulkanViewport>(*Device, CreateInfo.PresentationTarget.GetNativeWindowHandle(),
					CreateInfo.SizeX, CreateInfo.SizeY, CreateInfo.bIsFullscreen, CreateInfo.PreferredPixelFormat,
					CreateInfo.PresentationPolicy);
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
		requiref(GRenderingThread,
			"Inline Vulkan viewport creation requires a running rendering thread.");
		Tasks::FTaskEvent Completed("CreateInlineVulkanViewport");
		std::exception_ptr Failure;
		ENQUEUE_RENDER_COMMAND(CreateInlineVulkanViewport)(
			[Create = std::move(Create), Completed, &Failure](FRHICommandListImmediate& Commands) mutable {
				try { Commands.GetExecutor().ExecuteSynchronousOperation(false, std::move(Create)); }
				catch (...) { Failure = std::current_exception(); }
				Completed.Trigger();
			});
		require(Completed.Wait());
		if (Failure) std::rethrow_exception(Failure);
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
		ENQUEUE_RENDER_COMMAND(ResizeViewport)(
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
