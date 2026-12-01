#pragma once

#include "DObject/TransactionDiff.h"

namespace Durin
{
	// Slots are ordered by the archive. A table entry is allocated on its first use.
	template<typename Visitor>
	auto VisitTransactionReferenceIndices(const FSerializedObject& Data, const FTransactionSerializationContext& Context,
		Visitor&& Visit) -> FTransactionCaptureResult
	{
		size_t Count = 0, End = 0;
		const FByteView Bytes(*Data.SerializedData);
		for (const uint64 Offset : Context.ReferenceOffsets)
		{
			if (Offset < End || Offset > Bytes.size() || Bytes.size() - Offset < sizeof(int32))
				return std::unexpected("Transaction reference slot exceeds the serialized layout.");
			End = Offset + sizeof(int32);
			int32 Index;
			std::memcpy(&Index, Bytes.data() + Offset, sizeof(Index));
			if constexpr (std::endian::native != std::endian::little) Index = std::byteswap(Index);
			if (Index < -1 || (Index >= 0 && (size_t(Index) >= Data.ReferencedObjects.size() || size_t(Index) > Count)))
				return std::unexpected("Transaction reference index is invalid.");
			if (Index >= 0 && size_t(Index) == Count) ++Count;
			Visit(Offset, Index);
		}
		if (Count != Data.ReferencedObjects.size())
			return std::unexpected("Transaction reference layout does not cover its table.");
		return {};
	}
}

namespace Durin::DiffUtil
{
	auto GetArchetypeDiffableObject(const FDiffableObject& Restored, const DObject* Object) -> std::expected<FDiffableObject, std::string>;
}
