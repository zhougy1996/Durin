#pragma once

#include "CoreMinimal.h"

#include "RHIResources.h"

namespace Durin
{
	// Accounts for owned CPU upload sources and Uniform reservation capacity.
	class FRHIBufferUploadAccounting final
	{
	public:
		RHI_API static auto Track(uint64 Bytes)
			-> std::shared_ptr<const FRHIBufferUploadAccounting>;
		RHI_API ~FRHIBufferUploadAccounting();
		RHI_API static auto RecordBackingAdmission(uint64 Bytes, uint64 Capacity, bool bAcquire) -> void;
		FRHIBufferUploadAccounting(const FRHIBufferUploadAccounting&) = delete;
		auto operator=(const FRHIBufferUploadAccounting&) -> FRHIBufferUploadAccounting& = delete;
		auto GetBytes() const -> uint64 { return Bytes; }
	private:
		explicit FRHIBufferUploadAccounting(uint64 InBytes) : Bytes(InBytes) {}
		uint64 Bytes;
	};

	// Immutable CPU payload, not an RHI resource. Sharing it never duplicates bytes.
	class FRHIBufferUploadData final
	{
	public:
		RHI_API static auto Copy(FByteView Data)
			-> std::shared_ptr<const FRHIBufferUploadData>;
		RHI_API static auto Take(FByteBuffer Data)
			-> std::shared_ptr<const FRHIBufferUploadData>;
		// A stateless fill callback runs once per nonempty segment on replay.
		// It must initialize all output bytes without reading the mapping or
		// retaining it. Input storage moves with the command, never the graph.
		template<typename T, typename Output = T, auto Encode = nullptr>
		requires (std::is_trivially_copyable_v<T> && std::is_trivially_copyable_v<Output>)
		static auto TakeSegments(std::vector<std::vector<T>> Segments) -> std::shared_ptr<const FRHIBufferUploadData>
		{
			using FSegments = std::vector<std::vector<T>>;
			constexpr bool Raw = std::is_same_v<decltype(Encode), std::nullptr_t>;
			if constexpr (Raw) static_assert(std::is_same_v<T, Output>);
			else static_assert(std::is_nothrow_invocable_v<decltype(Encode), std::span<const T>, std::span<std::byte>>);
			auto Result = std::shared_ptr<FRHIBufferUploadData>(new FRHIBufferUploadData);
			uint64 Capacity = 0;
			for (const auto& Segment : Segments)
			{
				Capacity += Segment.capacity() * sizeof(T);
				if (Segment.empty()) continue;
				require(Segment.size() <= (UINT32_MAX - Result->Size) / sizeof(Output));
				if constexpr (Raw)
					Result->Contiguous = Result->Size ? FByteView{} : std::as_bytes(std::span(Segment));
				Result->Size += Segment.size() * sizeof(Output);
			}
			require(Result->Size);
			Result->SegmentOwner = std::make_shared<const FSegments>(std::move(Segments));
			Result->Fill = [](const void* Source, std::byte* Out) {
				for (const auto& Segment : *static_cast<const FSegments*>(Source))
				{
					if (Segment.empty()) continue;
					const size_t Bytes = Segment.size() * sizeof(Output);
					if constexpr (Raw) std::memcpy(Out, Segment.data(), Bytes);
					else Encode(std::span<const T>(Segment), std::span<std::byte>(Out, Bytes));
					Out += Bytes;
				}
			};
			Result->Accounting = FRHIBufferUploadAccounting::Track(Capacity);
			return Result;
		}

		auto GetSize() const -> size_t { return Size; }
		auto GetData() const -> FByteView
		{
			require(!Fill || !Contiguous.empty());
			if (Fill) return Contiguous;
			return CopiedBytes ? FByteView(CopiedBytes.get(), Size) : FByteView(Owned);
		}
		auto GetContiguousData() const -> FByteView { return Fill ? Contiguous : GetData(); }
		RHI_API auto CopyTo(void* Destination) const -> void;
		auto GetOwnedPayloadBytes() const -> uint64 { return Accounting->GetBytes(); }
	private:
		FRHIBufferUploadData() = default;
		// Declared first so storage is freed before its accounting owner.
		std::shared_ptr<const FRHIBufferUploadAccounting> Accounting;
		FByteBuffer Owned;
		std::unique_ptr<std::byte[]> CopiedBytes;
		std::shared_ptr<const void> SegmentOwner;
		FByteView Contiguous;
		void (*Fill)(const void*, std::byte*) = nullptr;
		size_t Size = 0;
	};
}
