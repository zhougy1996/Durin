#pragma once

#include "CoreMinimal.h"

#include "Math/MathFwd.h"
#include "Misc/ViewportPresentationTypes.h"

namespace Durin
{
	// A successful draw names the output generation. A presentation receipt is
	// published only when that texture was consumed by a successful viewport present.
	// Contains no Engine or UObject references and may outlive its producer.
	class FViewportOutputReceipt
	{
	public:
		auto RecordProduced(uint64 Generation, bool bFailed = false) -> void
		{
			Failed.store(bFailed, std::memory_order_release);
			Produced.store(Generation, std::memory_order_release);
		}
		auto HasFailed() const -> bool { return Failed.load(std::memory_order_acquire); }
		auto GetProduced() const -> uint64 { return Produced.load(std::memory_order_acquire); }
		auto RecordPresented(uint64 Generation, const FViewportPresentationId& Viewport) -> void
		{
			if (!Generation || !Viewport) return;
			std::lock_guard Lock(Mutex);
			PresentedGeneration = Generation; PresentingViewport = Viewport;
		}
		auto IsPresented(uint64 Generation, const FViewportPresentationId& Viewport) const -> bool
		{
			std::lock_guard Lock(Mutex);
			return Generation != 0 && Generation == PresentedGeneration && Viewport && PresentingViewport == Viewport;
		}
		auto GetPresentation() const -> std::pair<uint64, FViewportPresentationId>
		{ std::lock_guard Lock(Mutex); return {PresentedGeneration, PresentingViewport}; }
	private:
		std::atomic<uint64> Produced = 0;
		std::atomic<bool> Failed = false;
		mutable std::mutex Mutex;
		uint64 PresentedGeneration = 0;
		FViewportPresentationId PresentingViewport;
	};
	// An immutable lease. Batches can compare resources without inspecting a backend object.
	class IMonaRenderResource
	{
	public:
		virtual ~IMonaRenderResource() = default;
		virtual auto Matches(const IMonaRenderResource& Other) const -> bool { return this == &Other; }
	};
	using FMonaResourceHandle = std::shared_ptr<const IMonaRenderResource>;

	// Capture the lease and its receipt together. Production can complete later in command order.
	struct FMonaDisplayResource
	{
		FMonaResourceHandle Texture;
		std::shared_ptr<FViewportOutputReceipt> Receipt;
	};

	class IViewportDisplaySource
	{
	public:
		virtual ~IViewportDisplaySource() = default;

		// Makes the resource for the requested physical pixel size observable before this call returns.
		virtual auto PrepareDisplay(const FVector2f& DesiredSize) -> void = 0;

		virtual auto AcquireDisplayResource() const -> FMonaDisplayResource = 0;
		// Demand applies to one UI frame. Hidden/clipped consumers do not require
		// the producer to render a full scene just to keep its old texture alive.
		virtual auto OnDisplaySubmitted() -> void {}
	};
}
