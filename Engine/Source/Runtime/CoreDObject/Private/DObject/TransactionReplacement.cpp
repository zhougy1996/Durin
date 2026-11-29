#include "DObject/TransactionSerialization.h"
#include "DObject/TransactionDiff.h"
#include "DObject/ObjectGraphReplacement.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Object.h"

namespace Durin
{
	auto FSerializedObjectCapture::HasReplacementReferences(const FObjectReplacementMap& Map) const -> bool
	{
		for (const auto* Reference : {&Info.Target, &Info.Class, &Info.Outer, &Info.Package})
			if (Map.Find(Reference->Resolve())) return true;
		if (Data)
		{
			for (const auto& Ref : Data->ReferencedObjects) if (Map.Find(Ref.Resolve())) return true;
			for (const auto& Key : Data->WeakReferencedObjects) if (Map.Find(ResolveObjectKey(Key))) return true;
		}
		return false;
	}

	auto PrepareSerializedObjectReplacement(const FSerializedObjectCapture& Source,
		const FObjectReplacementMap& Map) -> std::expected<FSerializedObjectCapture, std::string>
	{
		if (!Source.Data || !Source.Context) return std::unexpected("Replacement capture is incomplete.");
		FSerializedObjectCapture Result = Source;
		for (auto* Reference : {&Result.Info.Target, &Result.Info.Class, &Result.Info.Outer, &Result.Info.Package})
		{
			auto Replacement = Reference->CreateReplacement(Map);
			if (!Replacement) return std::unexpected(Replacement.error());
			*Reference = std::move(*Replacement);
		}
		std::shared_ptr<FSerializedObject> Data;
		for (size_t Index = 0; Index < Source.Data->ReferencedObjects.size(); ++Index)
		{
			const auto& Reference = Source.Data->ReferencedObjects[Index];
			auto Replacement = Reference.CreateReplacement(Map);
			if (!Replacement) return std::unexpected(Replacement.error());
			if (Reference.GetKey() == Replacement->GetKey() && Reference == *Replacement) continue;
			if (!Data) Data = std::make_shared<FSerializedObject>(*Source.Data);
			Data->ReferencedObjects[Index] = std::move(*Replacement);
		}
		for (size_t Index = 0; Index < Source.Data->WeakReferencedObjects.size(); ++Index)
		{
			const auto Key = Source.Data->WeakReferencedObjects[Index];
			auto Replacement = Map.RemapObjectKey(Key, true);
			if (!Replacement) return std::unexpected(ToString(Replacement.error()));
			if (Key == *Replacement) continue;
			if (!Data) Data = std::make_shared<FSerializedObject>(*Source.Data);
			Data->WeakReferencedObjects[Index] = *Replacement;
		}
		if (Data) Result.Data = std::move(Data);
		auto* Target = Result.Info.Target.Resolve();
		if (!Target) return std::unexpected("Replacement capture target is unavailable.");
		if (auto Valid = ValidateSerializedObjectIdentity(*Target, Result); !Valid) return std::unexpected(Valid.error());
		return Result;
	}

	auto DiffUtil::PrepareObjectReplacement(const FDiffableObject& Source,
		const FObjectReplacementMap& Map) -> std::expected<FDiffableObject, std::string>
	{
		auto Capture = PrepareSerializedObjectReplacement({Source.SerializedObject, Source.ObjectInfo, Source.SerializationContext}, Map);
		if (!Capture) return std::unexpected(Capture.error());
		return FDiffableObject{std::move(Capture->Info), std::move(Capture->Data), std::move(Capture->Context), Source.SerializedTaggedData};
	}

}
