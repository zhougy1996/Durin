#pragma once

#include "CoreMinimal.h"
#include "MetalAutoreleasePool.h"
#include "MetalTexture.h"
#include "MetalResourceDescriptors.h"
#include "RHIResources.h"
#include "Misc/ViewportPresentationTypes.h"
#include <QuartzCore/QuartzCore.hpp>

namespace Durin
{
	class FMetalViewport final : public FRHIViewport
	{
	public:
		FMetalViewport(NS::SharedPtr<MTL::Device> InDevice, FMetalDeviceProfile InProfile, NS::SharedPtr<CA::MetalLayer> InLayer,
			uint32 Width, uint32 Height, EPixelFormat InFormat, EViewportPresentationPolicy InPolicy)
			: Device(std::move(InDevice)), Profile(InProfile), Layer(std::move(InLayer)), Format(InFormat),
			  RequestedPresentationPolicy(InPolicy)
		{
			Layer->setDevice(Device.get());
			Layer->setPixelFormat(ToMetalPixelFormat(Format));
			Layer->setFramebufferOnly(false);
			// Keep the pool fixed: three-drawable direct display can throttle unsynchronized windows.
			Layer->setMaximumDrawableCount(2);
			Resize(Width, Height);
			ApplyRequestedPresentationPolicy();
		}
		~FMetalViewport() override
		{
			const FMetalAutoreleasePool Pool;
			ReleasePresentationTarget();
			Device.reset();
		}
		auto ReleasePresentationTarget() -> void override
		{
			const FMetalAutoreleasePool Pool;
			// All presentation blits use the same command queue. Wait outside the
			// snapshot lock, while completion handlers still own their drawables.
			if (LastPresent)
			{
				LastPresent->waitUntilCompleted();
				LastPresent.reset();
			}
			std::lock_guard Lock(Mutex);
			BackBuffer = nullptr;
			Layer.reset();
			PublishedPresentMode.store(EViewportPresentMode::Unavailable, std::memory_order_relaxed);
		}
		auto Resize(uint32 Width, uint32 Height) -> bool
		{
			const FMetalAutoreleasePool Pool;
			if (!Width || !Height) return false;
			auto Desc = FRHITextureCreateDesc::Create2D(
				"Metal viewport back buffer", Width, Height, Format);
			Desc.SetFlags(ETextureCreateFlags::RenderTargetable
				| ETextureCreateFlags::ShaderResource
				| ETextureCreateFlags::SourceCopy
				| ETextureCreateFlags::CPUReadback);
			const auto Plan = Profile.ResolveTexture(Desc);
			if (!Plan) return false;
			auto Native = MakeMetalTextureDescriptor(*Plan);
			if (!Native) return false;
			auto Texture = NS::TransferPtr(Device->newTexture(Native.get()));
			if (!Texture) return false;
			{
				std::lock_guard Lock(Mutex);
				if (!Layer) return false;
				BackBuffer = new FMetalTexture(Desc, std::move(Texture));
				Layer->setDrawableSize(CGSizeMake(Width, Height));
			}
			return true;
		}
		auto GetBackBuffer(FRHICommandListImmediate&) -> TRefCountPtr<FRHITexture> override
		{ return SnapshotBackBuffer(); }
		auto SnapshotBackBuffer() const -> FTextureRHIRef
		{
			std::lock_guard Lock(Mutex);
			return BackBuffer;
		}
		auto RequestPresentationPolicy(EViewportPresentationPolicy Policy) -> void override
		{ RequestedPresentationPolicy.store(Policy, std::memory_order_relaxed); }
		auto GetPresentMode() const -> EViewportPresentMode override
		{ return PublishedPresentMode.load(std::memory_order_relaxed); }
		// Apply on the native drawing boundary, never on the application-thread request.
		auto ApplyRequestedPresentationPolicy() -> void
		{
			const auto Policy = RequestedPresentationPolicy.load(std::memory_order_relaxed);
			std::lock_guard Lock(Mutex);
			if (!Layer || AppliedPresentationPolicy == Policy) return;
			const FMetalAutoreleasePool Pool;
			const bool bSync = Policy == EViewportPresentationPolicy::FramePaced;
			Layer->setDisplaySyncEnabled(bSync);
			const bool bActualSync = Layer->displaySyncEnabled();
			PublishedPresentMode.store(BackBuffer
				? (bActualSync ? EViewportPresentMode::Fifo : EViewportPresentMode::Immediate)
				: EViewportPresentMode::Unavailable, std::memory_order_relaxed);
			AppliedPresentationPolicy = Policy;
			DURIN_INFO("Metal viewport presentation: policy={}, requestedSync={}, displaySyncEnabled={}, maximumDrawableCount={}.",
				Policy == EViewportPresentationPolicy::FramePaced ? "FramePaced"
					: Policy == EViewportPresentationPolicy::Unsynchronized ? "Unsynchronized" : "BestEffort",
				bSync, bActualSync, Layer->maximumDrawableCount());
		}
		auto TrackPresent(const NS::SharedPtr<MTL::CommandBuffer>& Command) -> void { LastPresent = Command; }
		auto GetLayer() const -> CA::MetalLayer* { return Layer.get(); }
		auto GetFormat() const -> EPixelFormat override { return Format; }
	private:
		NS::SharedPtr<MTL::Device> Device;
		const FMetalDeviceProfile Profile;
		NS::SharedPtr<CA::MetalLayer> Layer;
		NS::SharedPtr<MTL::CommandBuffer> LastPresent;
		EPixelFormat Format;
		mutable std::mutex Mutex;
		FTextureRHIRef BackBuffer;
		std::atomic<EViewportPresentationPolicy> RequestedPresentationPolicy;
		std::optional<EViewportPresentationPolicy> AppliedPresentationPolicy;
		std::atomic<EViewportPresentMode> PublishedPresentMode{EViewportPresentMode::Unavailable};
	};

}
