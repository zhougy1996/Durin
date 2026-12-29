#pragma once

#include "CoreMinimal.h"
#include "RHICompletion.h"

namespace Durin
{
	class FRHIBuffer;
	class IRHICommandContext;

	// A recorded discard write owns its mapping until replay or abandonment.
	class FRHIBufferMappedWrite
	{
	public:
		virtual ~FRHIBufferMappedWrite() = default;
		virtual auto GetData() const -> void* = 0;
		virtual auto Commit(IRHICommandContext& Context, FRHIBuffer* Buffer,
			uint32 Offset, uint32 Size) -> void = 0;
	};

	// One mapped slice. External references cover CPU locks, recorded commands,
	// current bindings and submissions; completion metadata covers every GPU use.
	class FRHIDynamicBufferWriteRange final
	{
	public:
		FRHIDynamicBufferWriteRange(std::shared_ptr<void> InOwner, std::byte* PageData, uint32 InOffset, uint32 InSize)
			: Owner(std::move(InOwner)), Offset(InOffset), Size(InSize)
		{
			require(Owner && PageData && Size);
			Data = PageData + Offset;
		}
		auto GetData() const -> void* { return Data; }
		auto GetOwner() const -> const std::shared_ptr<void>& { return Owner; }
		auto GetOffset() const -> uint32 { return Offset; }
		auto GetSize() const -> uint32 { return Size; }
		// Backend replaces the page owner with a slice owner before publishing the lock.
		// That slice must retain the same page and mapped address.
		auto SetOwner(std::shared_ptr<void> InOwner) -> void { require(InOwner); Owner = std::move(InOwner); }
		auto AddGPUUse(const FRHIGPUSyncPointRef& Signal) -> void
		{
			std::lock_guard Lock(Mutex);
			require(Uses.Add(Signal));
		}
		// The page must hold the only strong reference. Borrow it without incrementing the count.
		static auto IsReusable(const std::shared_ptr<FRHIDynamicBufferWriteRange>& Range) -> bool
		{
			if (Range.use_count() != 1) return false;
			std::lock_guard Lock(Range->Mutex);
			return Range.use_count() == 1 && Range->Uses.IsRetirementEligible();
		}
	private:
		std::shared_ptr<void> Owner;
		void* Data;
		std::mutex Mutex;
		FRHIRetirementPrerequisites Uses;
		const uint32 Offset;
		const uint32 Size;
	};
}
