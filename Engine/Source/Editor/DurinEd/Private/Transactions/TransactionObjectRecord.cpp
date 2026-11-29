#include "Transactions/Transactor.h"
#include "Threading/RunnableThread.h"
#include "CoreGlobals.h"

#include "DObject/Class.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "DObject/Property.h"
#include "DObject/TransactionObjectAnnotation.h"
#include "DObject/ObjectGraphReplacement.h"

namespace Durin
{
	auto FTransaction::FWholeObjectData::HasReplacementReferences(const FObjectReplacementMap& Map) const -> bool
	{
		class FCheck final : public FReferenceCollector
		{
		public:
			explicit FCheck(const FObjectReplacementMap& InMap) : Map(InMap) {}
			auto AddReferencedObject(DObject*& Object) -> void override { bMapped |= Map.Find(Object) != nullptr; }
			const FObjectReplacementMap& Map;
			bool bMapped = false;
		} Check(Map);
		AddReferencedObjects(Check);
		if (Check.bMapped) return true;
		for (const auto* State : {&SerializedObject, &SerializedObjectFlip})
			if (*State && (*State)->GetSerializedCapture().HasReplacementReferences(Map)) return true;
		return false;
	}

	auto FTransaction::FWholeObjectData::Reinstance(const FObjectReplacementMap& Map) -> FTransactionCaptureResult
	{
		auto Reference = Target.CreateReplacement(Map);
		if (!Reference) return std::unexpected(Reference.error());
		const bool bTargetChanged = Target.GetKey() != Reference->GetKey();
		if (auto* Object = Target.Get(); Object && !bTargetChanged)
			for (auto* Outer = Object->GetOuter(); Outer; Outer = Outer->GetOuter())
				if (Map.Find(Outer)) return std::unexpected("The snapshot target has no replacement under its reinstanced owner.");
		Target = std::move(*Reference);
		for (auto* State : {&SerializedObject, &SerializedObjectFlip})
			if (*State)
			{
				auto Observation = DiffUtil::PrepareObjectReplacement((*State)->Observation, Map);
				if (!Observation) return std::unexpected(Observation.error());
				(*State)->Observation = std::move(*Observation);
				auto Annotation = ReinstanceTransactionAnnotation((*State)->Annotation, Map);
				if (!Annotation) return std::unexpected(Annotation.error());
			}
		if (!SerializedObject) return std::unexpected("Transaction object state is unavailable.");
		if (bTargetChanged)
		{
			const auto Policy = SerializedObject->GetSerializedCapture();
			auto* Object = Target.Get();
			if (!Object) return std::unexpected("Replacement target is unavailable.");
			auto Current = CaptureSerializedObject(*Object, &Policy);
			if (!Current) return std::unexpected(Current.error());
			if (!Policy.HasSameSchema(*Current) || (SerializedObjectFlip &&
				(!SerializedObjectFlip->GetSerializedCapture().HasSameSchema(*Current)
					|| SerializedObjectFlip->Observation.SerializationContext->ExcludedMembers != Policy.Context->ExcludedMembers)))
				return std::unexpected("Replacement target has an incompatible transaction schema.");
		}
		return {};
	}

	auto FTransaction::FWholeObjectData::Capture(DObject& Object, const FSerializedObject* CapturePolicy,
		const FSerializedObject* PreviousSnapshot) -> std::expected<FTransaction::FWholeObjectData::FSerializedObject, std::string>
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (!CanTransactObject(Object) && !(CapturePolicy && CapturePolicy->Observation.ObjectInfo.Target.Get() == &Object && Object.IsGarbage()))
			return std::unexpected("Transaction capture requires a live object or a transactional published default graph.");
		if (CapturePolicy && CapturePolicy->Observation.ObjectInfo.Target.Get() != &Object)
			return std::unexpected("Transaction capture policy belongs to a different object.");
		DObjectForceRegistration(Object.GetClass());
		if (!IsValid(Object.GetClass())) return std::unexpected("Transaction class metadata is unavailable.");
		const FSerializedObjectInfo Info{FPersistentObjectRef(&Object), FPersistentObjectRef(Object.GetClass()),
			FPersistentObjectRef(Object.GetOuter()), FPersistentObjectRef(Object.GetPackage()), CaptureTransactionObjectIdentity(Object), Object.GetObjectFlags(), Object.IsGarbage()};
		FSerializedObject State;
		try
		{
			// UE 5.8 FSerializedObject::SetObject captures supplemental state before Serialize.
			const auto* PreviousState = PreviousSnapshot ? PreviousSnapshot : CapturePolicy;
			const auto Previous = PreviousState ? PreviousState->Annotation : nullptr;
			State.Annotation = Previous ? Previous->CreateSnapshot(Object) : Object.FindOrCreateTransactionAnnotation();
			const auto Policy = CapturePolicy ? CapturePolicy->GetSerializedCapture() : FSerializedObjectCapture{};
			auto Captured = CaptureSerializedObject(Object, CapturePolicy ? &Policy : nullptr, &State.Observation);
			if (!Captured) return std::unexpected(Captured.error());
			State.Observation.ObjectInfo = Info;
		}
		catch (const std::exception& Error) { return std::unexpected(std::format("Transaction serialization capture threw: {}", Error.what())); }
		catch (...) { return std::unexpected("Transaction serialization capture threw an unknown exception."); }
		return State;
	}

	auto FTransaction::FWholeObjectData::FSerializedObject::AddReferencedObjects(FReferenceCollector& Collector) const -> void
	{
		Observation.AddReferencedObjects(Collector);
		if (Annotation) Annotation->AddReferencedObjects(Collector);
	}

	auto FTransaction::FWholeObjectData::FSerializedObject::TryGetAllocatedSize(size_t& OutBytes) const -> bool
	{
		// Account the retained identity once, together with its transfer allocations.
		size_t Total = 0;
		if (!Observation.TryGetAllocatedSize(Total)) return false;
		if (Annotation)
		{
			size_t Size = 0;
			try { Size = Annotation->GetAllocatedSize(); } catch (...) { return false; }
			if (Size > std::numeric_limits<size_t>::max() - Total) return false;
			Total += Size;
		}
		OutBytes = Total; return true;
	}

	auto FTransaction::FWholeObjectData::CaptureWhole(DObject& Object)
		-> std::expected<FTransaction::FWholeObjectData, std::string>
	{
		FTransaction::FWholeObjectData Record;
		Record.Target = FPersistentObjectRef(&Object);
		auto State = Capture(Object);
		if (!State) return std::unexpected(State.error());
		Record.SerializedObject = std::move(*State);
		return Record;
	}

	auto FTransaction::FWholeObjectData::HasChanges() const -> bool
	{
		return FinalizedChange.has_value() || (SerializedObject && SerializedObject->GetAnnotation())
			|| (SerializedObjectFlip && SerializedObjectFlip->GetAnnotation());
	}

	auto FTransaction::FWholeObjectData::HasExpired() const noexcept -> bool
	{
		const auto Expired = [](const auto& State) {
			return State && State->GetAnnotation() && State->GetAnnotation()->HasExpired();
		};
		return Expired(SerializedObject) || Expired(SerializedObjectFlip);
	}

	auto FTransaction::FWholeObjectData::CaptureAfter() -> void
	{
		if (bFinalized) return;
		bFinalized = true;
		if (!SerializedObject) throw std::runtime_error("Transaction object initial state is unavailable.");
		auto* Object = Target.Get();
		if (!Object) throw std::runtime_error("Transaction final capture target is unavailable.");
		auto State = Capture(*Object, &*SerializedObject);
		if (!State) throw std::runtime_error(State.error());
		if (!SerializedObject->HasSameSchema(*State)) throw std::runtime_error("Transaction field schema changed during recording.");
		auto Diff = DiffUtil::GenerateObjectDiff(SerializedObject->Observation, State->Observation);
		if (!Diff) throw std::runtime_error(Diff.error());
		auto& Change = *Diff;
		if (Change.HasChanges() || *SerializedObject->Observation.SerializedObject != *State->Observation.SerializedObject)
		{
			// UE keeps the delta; the current load slot supplies identity when the event is delivered.
			static_cast<FTransactionObjectId&>(Change) = {};
			FinalizedChange = std::move(Change);
		}
		SerializedObjectFlip = std::move(*State);
	}

	auto FTransaction::FWholeObjectData::CaptureInverse() -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (!SerializedObject) throw std::runtime_error("Transaction object initial state is unavailable.");
		auto* Object = Target.Get();
		if (!Object) throw std::runtime_error("Transaction inverse capture target is unavailable.");
		auto State = Capture(*Object, &*SerializedObject);
		if (!State) throw std::runtime_error(State.error());
		if (!SerializedObject->HasSameSchema(*State)) throw std::runtime_error("Transaction serialized field schema changed.");
		// Preserve the lifecycle transition recorded at finalization.
		if (SerializedObjectFlip)
			State->Observation.ObjectInfo.bIsPendingKill = SerializedObjectFlip->Observation.ObjectInfo.bIsPendingKill;
		SerializedObjectFlip = std::move(*State);
	}

	auto FTransaction::FWholeObjectData::Apply(EPropertyChangeOrigin Origin) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		auto* Object = Target.Get();
		if (!Object) throw std::runtime_error("Transaction restore target is unavailable.");
		if (SerializedObject->Annotation)
			if (auto Valid = SerializedObject->Annotation->Validate(); !Valid) throw std::runtime_error(Valid.error());
		LoadSerializedObject(*Object, SerializedObject->GetSerializedCapture());
		// Per-member notifications describe the fields this load actually replaced.
		auto Changes = DiffUtil::GenerateObjectDiff(SerializedObjectFlip->Observation, SerializedObject->Observation);
		if (!Changes) throw std::runtime_error(Changes.error());
		for (const auto Name : Changes->ChangedProperties)
			if (auto* Member = Object->GetClass()->FindPropertyByName(Name))
			{
				const FPropertyPathSegment Path{Member};
				Object->PostEditChangeProperty({.MemberProperty = Member, .LeafProperty = Member,
					.Path = {&Path, 1}, .ChangeType = EPropertyChangeType::ValueSet, .Origin = Origin});
			}
		Object->MarkPackageDirty();
		SerializedObject.swap(SerializedObjectFlip);
	}

	auto FTransaction::FWholeObjectData::NotifyObject(const FTransactionContext& Context,
		ETransactionObjectEventType Type, const std::shared_ptr<ITransactionObjectAnnotation>& CurrentAnnotation) const
		-> FTransactionCaptureResult
	{
		if (!FinalizedChange && !CurrentAnnotation) return {};
		auto* Object = Target.Get();
		if (!Object) return {};
		const auto& Baseline = SerializedObject;
		FTransactionObjectChange Change = FinalizedChange.value_or(FTransactionObjectChange{});
		static_cast<FTransactionObjectId&>(Change) = Baseline->Observation.ObjectInfo.Identity;
		Change.OriginalFlags = Baseline->Observation.ObjectInfo.Flags;
		if (Type == ETransactionObjectEventType::UndoRedo && Change.bHasPendingKillChange && !Object->IsGarbage())
		{
			const auto Policy = Baseline->GetSerializedCapture();
			auto Live = DiffUtil::GetDiffableObject(*Object, &Policy);
			if (!Live) return std::unexpected(Live.error());
			FDiffableObject Dead{.ObjectInfo = Baseline->Observation.ObjectInfo};
			Dead.ObjectInfo.bIsPendingKill = true;
			auto Diff = DiffUtil::GenerateObjectDiff(Dead, *Live);
			if (!Diff) return std::unexpected(Diff.error());
			Change = std::move(*Diff);
		}
		Object = Target.Get();
		if (!Object) return std::unexpected("Transaction event target became unavailable.");
		Object->PostTransacted({Context.TransactionId, Context.OperationId, Type, std::move(Change), CurrentAnnotation});
		return {};
	}

	auto FTransaction::FWholeObjectData::Snapshot(const FTransactionContext& Context,
		std::span<const FName> Properties) -> FTransactionCaptureResult
	{
		auto* Object = Target.Get();
		if (!Object || !SerializedObject) return std::unexpected("Transaction snapshot baseline is unavailable.");
		auto Current = Capture(*Object, &*SerializedObject, LastSnapshot.get());
		if (!Current) return std::unexpected(Current.error());
		const auto& Previous = LastSnapshot ? *LastSnapshot : *SerializedObject;
		auto Diff = DiffUtil::GenerateObjectDiff(Previous.Observation, Current->Observation);
		if (!Diff) return std::unexpected(Diff.error());
		const auto& Original = Previous.Observation.ObjectInfo;
		FTransactionObjectChange Change(Original.Identity, Original.Flags);
		Change.ChangedProperties = std::move(Diff->ChangedProperties);
		if (!Properties.empty())
			std::erase_if(Change.ChangedProperties, [&](FName Name) { return !std::ranges::contains(Properties, Name); });
		auto Annotation = Current->Annotation;
		LastSnapshot = std::make_shared<const FSerializedObject>(std::move(*Current));
		Object = Target.Get();
		if (!Object) return std::unexpected("Transaction snapshot target became unavailable.");
		if (Change.HasChanges() || Annotation)
			Object->PostTransacted({Context.TransactionId, Context.OperationId, ETransactionObjectEventType::Snapshot,
				std::move(Change), std::move(Annotation)});
		return {};
	}

	auto FTransaction::FWholeObjectData::AddReferencedObjects(FReferenceCollector& Collector) const -> void
	{
		Target.AddReferencedObjects(Collector);
		if (SerializedObject) SerializedObject->AddReferencedObjects(Collector);
		if (SerializedObjectFlip) SerializedObjectFlip->AddReferencedObjects(Collector);
		if (LastSnapshot) LastSnapshot->AddReferencedObjects(Collector);
	}

	auto FTransaction::FWholeObjectData::TryGetAllocatedSize(size_t& OutBytes) const -> bool
	{
		size_t Total = Target.GetAllocatedSize();
		auto Add = [&](size_t Value) {
			if (Total > std::numeric_limits<size_t>::max() - Value) return false;
			Total += Value; return true;
		};
		if (FinalizedChange && (FinalizedChange->ChangedProperties.capacity() > std::numeric_limits<size_t>::max() / sizeof(FName)
			|| !Add(FinalizedChange->ChangedProperties.capacity() * sizeof(FName)))) return false;
		for (const auto* State : {&SerializedObject, &SerializedObjectFlip})
			if (*State) { size_t Size = 0; if (!(**State).TryGetAllocatedSize(Size) || !Add(Size)) return false; }
		OutBytes = Total; return true;
	}

	auto FTransaction::FWholeObjectData::GetAffectedPackages() const -> std::vector<DPackage*>
	{
		std::vector<DPackage*> Result;
		for (const auto* State : {&SerializedObject, &SerializedObjectFlip})
			if (*State)
				if (auto* Package = Cast<DPackage>((**State).Observation.ObjectInfo.Package.Resolve()); Package && !std::ranges::contains(Result, Package))
					Result.push_back(Package);
		return Result;
	}
}
