#pragma once

#include "CoreMinimal.h"

#include "RHIAPI.h"

namespace Durin
{
	// Immutable CPU payload shared by graph declarations and recorded commands.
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
			for (const auto& Segment : Segments)
			{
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
			return Result;
		}

		auto GetSize() const -> size_t { return Size; }
		auto GetData() const -> FByteView
		{
			require(!Fill || !Contiguous.empty());
			if (Fill) return Contiguous;
			return Owned;
		}
		auto GetContiguousData() const -> FByteView { return Fill ? Contiguous : GetData(); }
		RHI_API auto CopyTo(void* Destination) const -> void;
	private:
		FRHIBufferUploadData() = default;
		FRHIBufferUploadData(const FRHIBufferUploadData&) = delete;
		auto operator=(const FRHIBufferUploadData&) -> FRHIBufferUploadData& = delete;
		FByteBuffer Owned;
		std::shared_ptr<const void> SegmentOwner;
		FByteView Contiguous;
		void (*Fill)(const void*, std::byte*) = nullptr;
		size_t Size = 0;
	};
}
