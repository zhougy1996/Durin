#include "Serialization/StructuredArchive.h"

namespace Durin
{
	auto FStructuredArchive::Open() -> FSlot
	{
		if (Serial) GetArchive().Fail(EArchiveFailureCode::MalformedSerializer, "Structured archive already opened.");
		return FSlot(*this, true);
	}

	FStructuredArchive::FSlot::FSlot(FStructuredArchive& InOwner, bool Present)
		: Owner(InOwner), Parent(Owner.Active), Id(0)
	{
		if (Present && !Owner.GetArchive().IsError()) Owner.Active = Id = ++Owner.Serial;
	}

	FStructuredArchive::FSlot::FSlot(FSlot&& Other) noexcept
		: Owner(Other.Owner), Parent(Other.Parent), Id(std::exchange(Other.Id, 0)) {}

	FStructuredArchive::FSlot::~FSlot()
	{
		if (Id) Owner.GetArchive().Fail(EArchiveFailureCode::UnbalancedScope, "Structured slot has no value.");
	}

	auto FStructuredArchive::FSlot::CheckActive() const -> bool
	{
		if (Owner.GetArchive().IsError()) return false;
		if (Id && Id == Owner.Active) return true;
		Owner.GetArchive().Fail(EArchiveFailureCode::UnbalancedScope, "Structured slot is inactive or already consumed.");
		return false;
	}

	auto FStructuredArchive::FSlot::Finish() -> void
	{
		Owner.Active = Parent;
		Id = 0;
	}

	auto FStructuredArchive::FSlot::SerializeString(std::string& Value, uint64 MaximumBytes) -> void
	{
		if (!CheckActive()) return;
		Owner.Formatter.SerializeString(Value, MaximumBytes);
		Finish();
	}

	auto FStructuredArchive::FSlot::SerializeBytes(FByteBuffer& Value, uint64 MaximumBytes) -> void
	{
		if (!CheckActive()) return;
		Owner.Formatter.SerializeBytes(Value, MaximumBytes);
		Finish();
	}

	auto FStructuredArchive::FSlot::SerializeByte(std::byte& Value) -> void
	{
		if (!CheckActive()) return;
		Owner.GetArchive().SerializeRawBytes(std::span(&Value, 1));
		Finish();
	}

	auto FStructuredArchive::FSlot::SerializeBlob(FByteBuffer& Value) -> void
	{
		if (!CheckActive()) return;
		Owner.GetArchive().SerializeByteBlob(Value);
		Finish();
	}

	auto FStructuredArchive::FSlot::SerializeBulkData(FArchiveBulkDataValue& Value, const FArchiveBulkDataParameters& Parameters) -> void
	{
		if (!CheckActive()) return;
		Owner.GetArchive().SerializeBulkData(Value, Parameters);
		Finish();
	}

	auto FStructuredArchive::FSlot::SerializeCustomStruct(void* Value, void (*Transfer)(FArchive&, void*)) -> void
	{
		if (!CheckActive()) return;
		auto& Ar = Owner.GetArchive();
		if (!Transfer || Ar.GetPurpose() == EArchivePurpose::AuthoredPackage || Ar.GetPurpose() == EArchivePurpose::CookedPackage)
			Ar.Fail(EArchiveFailureCode::UnsupportedOperation, "Tagged structs require declared fields.");
		else Transfer(Ar, Value);
		Finish();
	}

	auto FStructuredArchive::FFieldScope::OpenBoundSlot(FRecord& Record) -> FSlot
	{
		return FSlot(Record.Slot.Owner, Record.Slot.CheckActive());
	}

	auto FStructuredArchive::FSlot::EnterRecord() -> FRecord
	{
		return FRecord(std::move(*this));
	}

	FStructuredArchive::FRecord::FRecord(FSlot&& InSlot) : Slot(std::move(InSlot))
	{
		if (Slot.CheckActive()) Slot.Owner.Formatter.EnterRecord();
	}

	FStructuredArchive::FRecord::~FRecord()
	{
		Slot.CheckActive();
		Slot.Finish();
	}

	auto FStructuredArchive::FRecord::EnterField(std::string_view Name) -> FSlot
	{
		if (Slot.CheckActive()) Slot.Owner.Formatter.EnterField(Name);
		return FSlot(Slot.Owner, true);
	}

	auto FStructuredArchive::FRecord::TryEnterField(std::string_view Name, bool PresentOnSave) -> FSlot
	{
		const bool Present = Slot.CheckActive() && Slot.Owner.Formatter.TryEnterField(Name, PresentOnSave);
		return FSlot(Slot.Owner, Present);
	}

	auto FStructuredArchive::FSlot::EnterFixedArray(uint64 Count) -> FArray
	{
		return FArray(std::move(*this), Count);
	}

	FStructuredArchive::FArray::FArray(FSlot&& InSlot, uint64 FixedCount)
		: Slot(std::move(InSlot)), Count(FixedCount)
	{
		if (Slot.CheckActive()) Slot.Owner.Formatter.EnterFixedArray(Count);
	}

	auto FStructuredArchive::FSlot::EnterArray(uint64& Count, uint64 MaximumCount) -> FArray
	{
		return FArray(std::move(*this), Count, MaximumCount);
	}

	FStructuredArchive::FArray::FArray(FSlot&& InSlot, uint64& InOutCount, uint64 MaximumCount)
		: Slot(std::move(InSlot))
	{
		auto& Ar = Slot.Owner.GetArchive();
		if (Ar.IsLoading()) InOutCount = 0;
		if (!Slot.CheckActive()) return;
		if (Ar.IsSaving()) Count = InOutCount;
		if (Count <= MaximumCount) Slot.Owner.Formatter.EnterArray(Count);
		if (Ar.IsError()) return;
		if (Count > MaximumCount)
		{
			Ar.Fail(EArchiveFailureCode::LimitExceeded, "Structured array exceeds its element limit.");
			return;
		}
		InOutCount = Count;
	}

	FStructuredArchive::FArray::~FArray()
	{
		if (Slot.CheckActive() && Next != Count)
			Slot.Owner.GetArchive().Fail(EArchiveFailureCode::MalformedSerializer,
				"Structured array ended before all elements were consumed.");
		Slot.Finish();
	}

	auto FStructuredArchive::FArray::TryWriteNumericArray(FByteView Bytes) -> bool
	{
		if (!Slot.CheckActive() || Next || !Count || Bytes.empty() || !Slot.Owner.GetArchive().IsSaving()) return false;
		if (!Slot.Owner.Formatter.TryWriteNumericArray(Bytes)) return false;
		Next = Count;
		return true;
	}

	auto FStructuredArchive::FArray::TryWriteNumericMap(const FNumericMapRows& Rows) -> bool
	{
		if (!Slot.CheckActive() || Next || !Count || Rows.Count != Count || !Slot.Owner.GetArchive().IsSaving()) return false;
		if (!Rows.Source || !Rows.At || !Rows.KeySize || !Rows.ValueSize) return false;
		if (!Slot.Owner.Formatter.TryWriteNumericMap(Rows)) return false;
		Next = Count;
		return true;
	}

	auto FStructuredArchive::FArray::EnterElement() -> FSlot
	{
		if (Slot.CheckActive())
		{
			if (Next == Count) Slot.Owner.GetArchive().Fail(EArchiveFailureCode::MalformedSerializer,
				"Structured array has no remaining elements.");
			else ++Next;
		}
		return FSlot(Slot.Owner, true);
	}
}
