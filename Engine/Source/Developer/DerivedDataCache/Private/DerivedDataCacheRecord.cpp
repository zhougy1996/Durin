#include "DerivedDataCacheRecord.h"
#include "DerivedDataCacheRecordPrivate.h"
namespace Durin::DerivedData
{
	struct FCacheRecord::FState
	{
		FCacheKey Key;
		FCbObject Meta;
		std::vector<FValueWithId> Values;
	};

	FCacheRecordBuilder::FCacheRecordBuilder(FCacheKey Key)
		: State(std::make_shared<FCacheRecord::FState>())
	{
		State->Key = Key;
	}
	auto FCacheRecordBuilder::SetMeta(FCbObject Meta) -> bool
	{
		if (!Meta.IsValid()) State.reset();
		if (!State) return false;
		State->Meta = std::move(Meta);
		return true;
	}
	auto FCacheRecordBuilder::AddValue(FValueId Id, FValue Value) -> bool
	{
		if (State && Private::AddValue(State->Values, Id, std::move(Value))) return true;
		State.reset();
		return false;
	}
	auto FCacheRecordBuilder::Build() && -> std::expected<FCacheRecord, FCacheError>
	{
		auto Data = std::move(State);
		if (!Data || !Data->Key.IsValid())
			return std::unexpected(FCacheError{ECacheError::InvalidRequest, "Cache record builder is invalid or consumed."});
		if (!Data->Meta.IsValid())
		{
			FCbWriter Meta;
			auto Empty = Meta.SaveObject();
			if (!Empty) return std::unexpected(FCacheError{ECacheError::InvalidRequest, Empty.error()});
			Data->Meta = std::move(*Empty);
		}
		FCacheRecord Record;
		Record.State = std::move(Data);
		return Record;
	}
	auto FCacheRecord::GetKey() const -> FCacheKey { return State ? State->Key : FCacheKey{}; }
	auto FCacheRecord::GetMeta() const -> FCbObject { return State ? State->Meta : FCbObject{}; }
	auto FCacheRecord::GetValues() const -> std::span<const FValueWithId> { return State ? std::span(State->Values) : std::span<const FValueWithId>{}; }
	auto FCacheRecord::FindValue(FValueId Id) const -> const FValue*
	{
		const auto Values = GetValues();
		const auto It = std::ranges::lower_bound(Values, Id, {}, &FValueWithId::Id);
		return It != Values.end() && It->Id == Id ? &It->Value : nullptr;
	}
	auto FCacheRecord::RemoveValueData() const -> FCacheRecord
	{
		if (!State) return {};
		auto Data = std::make_shared<FState>(*State);
		for (auto& Item : Data->Values)
			Item.Value = Item.Value.RemoveData();
		FCacheRecord Result;
		Result.State = std::move(Data);
		return Result;
	}
	auto FCacheRecord::WithValues(std::span<const FValueWithId> Values) const -> std::expected<FCacheRecord, FCacheError>
	{
		if (!State || Values.size() != State->Values.size())
			return std::unexpected(FCacheError{ECacheError::InvalidRequest, "Record resolution requires all values."});
		return WithSelectedValues(Values);
	}
	auto FCacheRecord::WithSelectedValues(std::span<const FValueWithId> Values) const -> std::expected<FCacheRecord, FCacheError>
	{
		if (!State) return std::unexpected(FCacheError{ECacheError::InvalidRequest, "Record is empty."});
		auto Data = std::make_shared<FState>(*State);
		FValueId Previous;
		for (const auto& Actual : Values)
		{
			const auto It = std::ranges::lower_bound(Data->Values, Actual.Id, {}, &FValueWithId::Id);
			if (Actual.Id.IsNull() || (!Previous.IsNull() && Previous >= Actual.Id) || It == Data->Values.end()
				|| It->Id != Actual.Id || !Actual.Value.HasData() || !Actual.Value.IsValid() || It->Value.GetRawHash() != Actual.Value.GetRawHash()
				|| It->Value.GetRawSize() != Actual.Value.GetRawSize())
				return std::unexpected(FCacheError{ECacheError::Corrupt, "Resolved value identity mismatch."});
			Previous = Actual.Id;
			It->Value = Actual.Value;
		}
		FCacheRecord Record;
		Record.State = std::move(Data);
		return Record;
	}
} // namespace Durin::DerivedData
