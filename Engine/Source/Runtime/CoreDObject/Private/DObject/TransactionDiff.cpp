#include "TransactionDiffPrivate.h"

namespace Durin
{
	auto FDiffableObject::AddReferencedObjects(FReferenceCollector& Collector) const -> void
	{
		ObjectInfo.AddReferencedObjects(Collector);
		if (SerializedObject) SerializedObject->AddReferencedObjects(Collector);
	}

	auto DiffUtil::GetDiffableObject(DObject& Object, const FSerializedObjectCapture* CapturePolicy)
		-> std::expected<FDiffableObject, std::string>
	{
		FDiffableObject Observation;
		auto Captured = CaptureSerializedObject(Object, CapturePolicy, &Observation);
		if (!Captured) return std::unexpected(Captured.error());
		return Observation;
	}

	namespace
	{
		auto CompatibleCaptures(const FDiffableObject& A, const FDiffableObject& B) -> bool
		{
			return A.SerializedObject && B.SerializedObject && A.SerializationContext && B.SerializationContext
				&& A.ObjectInfo.Target == B.ObjectInfo.Target && A.ObjectInfo.Class == B.ObjectInfo.Class
				&& A.SerializationContext->IsCompatibleWith(*B.SerializationContext);
		}

		auto FindField(const FDiffableObject& State, const FSerializedTaggedData& Field)
		{
			return std::ranges::find_if(State.SerializedTaggedData, [&](const auto& Other) {
				return Other.DeclaringType == Field.DeclaringType && Other.Name == Field.Name && Other.bReflected == Field.bReflected;
			});
		}

		// Compare reference identities in a shared index space, preserving each field's byte offsets.
		auto Normalize(const FDiffableObject& State, FByteBuffer& Scratch, std::unordered_map<FObjectKey, int32>& Indices)
			-> std::expected<FByteView, std::string>
		{
			const auto& Data = *State.SerializedObject;
			uint64 End = 0;
			for (const auto& Field : State.SerializedTaggedData)
			{
				if (Field.Begin < End || Field.Begin > Field.End || Field.End > Data.SerializedData->size())
					return std::unexpected("Transaction diff ranges overlap or exceed serialized bytes.");
				End = Field.End;
			}
			if (!State.SerializationContext) return FByteView(*Data.SerializedData);
			auto Layout = VisitTransactionReferenceIndices(Data, *State.SerializationContext, [&](const auto& Slot, int32 Index) {
				if (Index < 0) return;
				const auto Key = Slot.bWeak ? Data.WeakReferencedObjects[Index] : Data.ReferencedObjects[Index].GetKey();
				int32 Common = Key.IsNull() ? -1 : Indices.try_emplace(Key, static_cast<int32>(Indices.size())).first->second;
				if (Common == Index) return;
				if (Scratch.empty()) Scratch = *Data.SerializedData;
				if constexpr (std::endian::native != std::endian::little) Common = std::byteswap(Common);
				std::memcpy(Scratch.data() + Slot.Offset, &Common, sizeof(Common));
			});
			if (!Layout) return std::unexpected(Layout.error());
			return FByteView(Scratch.empty() ? *Data.SerializedData : Scratch);
		}

		struct FComparisonBytes
		{
			FByteBuffer OldScratch, NewScratch;
			FByteView Before, After;
			auto Prepare(const FDiffableObject& A, const FDiffableObject& B) -> FTransactionCaptureResult
			{
				std::unordered_map<FObjectKey, int32> Indices;
				auto Old = Normalize(A, OldScratch, Indices);
				if (!Old) return std::unexpected(Old.error());
				auto New = Normalize(B, NewScratch, Indices);
				if (!New) return std::unexpected(New.error());
				Before = *Old;
				After = *New;
				return {};
			}
			auto HasChanged(const FSerializedTaggedData& Field, const FDiffableObject& Current) const -> bool
			{
				const auto Other = FindField(Current, Field);
				return Other == Current.SerializedTaggedData.end()
					|| !std::ranges::equal(Before.subspan(Field.Begin, Field.End - Field.Begin),
						After.subspan(Other->Begin, Other->End - Other->Begin));
			}
		};
	}

	auto DiffUtil::FindFirstChangedProperty(const FDiffableObject& Recorded, const FDiffableObject& Current,
		std::span<const FName> Properties) -> std::expected<FName, std::string>
	{
		if (!CompatibleCaptures(Recorded, Current))
			return std::unexpected("Transaction source comparison requires the same compatible target and schema.");
		FComparisonBytes Bytes;
		if (auto Ready = Bytes.Prepare(Recorded, Current); !Ready) return std::unexpected(Ready.error());
		for (FName Name : Properties)
		{
			bool Found = false;
			for (const auto& Field : Recorded.SerializedTaggedData)
			{
				if (!Field.bReflected || Field.Name != Name) continue;
				Found = true;
				if (Bytes.HasChanged(Field, Current)) return Name;
			}
			if (!Found) return Name;
		}
		return NAME_None;
	}

	auto DiffUtil::GenerateObjectDiff(const FDiffableObject& OldObject, const FDiffableObject& NewObject) -> std::expected<FTransactionObjectChange, std::string>
	{
		const auto& Before = OldObject.ObjectInfo; const auto& After = NewObject.ObjectInfo;
		const bool bResurrection = !OldObject.SerializedObject && Before.bIsPendingKill && !After.bIsPendingKill;
		if (!NewObject.SerializedObject || !NewObject.SerializationContext || Before.Target != After.Target || Before.Class != After.Class
			|| (!bResurrection && !CompatibleCaptures(OldObject, NewObject)))
			return std::unexpected("Transaction object diff requires the same compatible target and schema.");
		FTransactionObjectChange Change(Before.Identity, Before.Flags);
		Change.bHasPendingKillChange = Before.bIsPendingKill != After.bIsPendingKill;
		Change.bNameChanged = Before.Identity.OriginalName != After.Identity.OriginalName;
		Change.bOuterChanged = Before.Outer != After.Outer;
		Change.bNonPropertyDataChanged = Before.Flags != After.Flags || Before.Package != After.Package
			|| Before.Identity.OriginalPackagePath != After.Identity.OriginalPackagePath;
		FDiffableObject Archetype;
		if (bResurrection)
		{
			auto Baseline = GetArchetypeDiffableObject(NewObject);
			if (!Baseline) return std::unexpected(Baseline.error());
			Archetype = std::move(*Baseline);
		}
		const auto& OldData = bResurrection ? Archetype : OldObject;
		FComparisonBytes Bytes;
		if (auto Ready = Bytes.Prepare(OldData, NewObject); !Ready) return std::unexpected(Ready.error());
		for (const auto& Field : OldData.SerializedTaggedData)
			if (Field.bReflected && Bytes.HasChanged(Field, NewObject) && !std::ranges::contains(Change.ChangedProperties, Field.Name))
				Change.ChangedProperties.push_back(Field.Name);
		// Project out reflected ranges. This includes named native fields and raw
		// native bytes without mistaking shifted offsets for non-property changes.
		auto NativeBytes = [](const FDiffableObject& State, FByteView Bytes) -> FByteBuffer {
			FByteBuffer Result; size_t Offset = 0;
			for (const auto& Field : State.SerializedTaggedData)
			{
				Result.insert(Result.end(), Bytes.begin() + Offset, Bytes.begin() + Field.Begin);
				if (!Field.bReflected) Result.insert(Result.end(), Bytes.begin() + Field.Begin, Bytes.begin() + Field.End);
				Offset = Field.End;
			}
			Result.insert(Result.end(), Bytes.begin() + Offset, Bytes.end()); return Result;
		};
		Change.bNonPropertyDataChanged = Change.bNonPropertyDataChanged || NativeBytes(OldData, Bytes.Before) != NativeBytes(NewObject, Bytes.After);
		for (const auto& Field : NewObject.SerializedTaggedData)
			if (Field.bReflected && FindField(OldData, Field) == OldData.SerializedTaggedData.end()
				&& !std::ranges::contains(Change.ChangedProperties, Field.Name))
				Change.ChangedProperties.push_back(Field.Name);
		return Change;
	}
}
