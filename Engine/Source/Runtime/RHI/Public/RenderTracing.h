#pragma once

#include "CoreMinimal.h"
#include "Misc/Build.h"
#include "RHIAPI.h"

#if DURIN_BUILD_SHIPPING
#define DURIN_RENDER_TRACE(Channel, ...) ((void)0)
#else
#define DURIN_RENDER_TRACE(Channel, ...) \
	do { if (::Durin::RenderTracing::Enabled(::Durin::RenderTracing::EChannel::Channel)) { __VA_ARGS__; } } while (false)

namespace Durin
{
	class FRHICommandListBase;
}

namespace Durin::RenderTracing
{
	enum class EChannel : uint8
	{
		RDGPasses = 1, RHICmdLists = 2, RHITranslation = 4, RHISubmission = 8, All = 15
	};

	// Start and stop only at drained boundaries. A capture owns no engine objects.
	// Reuse the same allocation for successive calls. Stop before writing.
	class RHI_API FCapture final
	{
	public:
		explicit FCapture(uint32 Threads = 32, uint32 BytesPerThread = 64 * 1024);
		~FCapture();
		FCapture(const FCapture&) = delete;
		auto operator=(const FCapture&) -> FCapture& = delete;
		[[nodiscard]] auto Start(uint64 Call, EChannel Mask = EChannel::All) -> bool;
		void Stop();
		[[nodiscard]] auto Write(std::ostream& Output) const -> bool;
		[[nodiscard]] auto Dropped() const -> uint64;

	private:
		struct FData;
		std::unique_ptr<FData> Data;
		friend struct FWriter;
	};

	extern RHI_API std::atomic<uint8> Channels;
	inline auto Enabled(EChannel Mask) -> bool
	{
		return (Channels.load(std::memory_order_acquire) & static_cast<uint8>(Mask)) != 0;
	}

	// Graph-local indices are qualified by execution, including a separate warmup.
	RHI_API auto NewId() -> uint64;
	RHI_API void BeginGraph(uint64 Graph);
	RHI_API void BeginPass(uint64 Graph, uint32 Index, const FRHICommandListBase& List, std::string_view Name);
	RHI_API void EndPass(uint64 Graph, uint32 Index);
	RHI_API void TextureBatch(uint64 Graph, uint32 Index, const FRHICommandListBase& List, uint64 Count);
	RHI_API void LinkChild(const FRHICommandListBase& Parent, const FRHICommandListBase& Child);
	RHI_API void NativeSubmit(uint32 Payloads);
	// A nonzero depth opens or extends a parked FIFO. Zero ends the wait.
	RHI_API void NativeQueueDepth(uint32 Queue, uint64 Depth, bool Abandoned);
}
#endif
