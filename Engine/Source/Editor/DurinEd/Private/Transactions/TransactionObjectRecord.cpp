#include "Transactions/Transactor.h"
#include "Threading/RunnableThread.h"
#include "CoreGlobals.h"

#include "DObject/Class.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "DObject/Property.h"
#include "DObject/TransactionObjectAnnotation.h"

namespace Durin
{
	auto FTransaction::FWholeObjectData::Capture(DObject& Object, const FSerializedObject* CapturePolicy,
		const FSerializedObject* PreviousSnapshot, std::optional<std::span<const FName>> Properties) -> std::expected<FTransaction::FWholeObjectData::FSerializedObject, std::string>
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
			auto Captured = Properties ? DiffUtil::CapturePropertySnapshot(Object, CapturePolicy->Observation, *Properties)
				: CaptureSerializedObject(Object, CapturePolicy ? &CapturePolicy->Observation : nullptr);
			if (!Captured) return std::unexpected(Captured.error());
			State.Observation = std::move(*Captured);
			State.Observation.ObjectInfo = Info;
		}
		catch (const std::exception& Error) { return std::unexpected(std::format("Transaction serialization capture threw: {}", Error.what())); }
		catch (...) { return std::unexpected("Transaction serialization capture threw an unknown exception."); }
		return State;
	}

	auto FTransaction::FWholeObjectData::FSerializedObject::AddReferencedObjects(FReferenceCollector& Collector) -> void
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

	auto FTransaction::FWholeObjectData::CaptureAfter(std::vector<FName>* SnapshotChanges) -> void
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
		if (LastSnapshot && SnapshotChanges)
		{
			auto Changes = DiffUtil::DiffSnapshotProperties(LastSnapshot->Observation, SerializedObjectFlip->Observation);
			if (!Changes) throw std::runtime_error(Changes.error());
			*SnapshotChanges = std::move(*Changes);
		}
		LastSnapshot.reset();
		std::vector<FName>().swap(SnapshotProperties);
	}

	auto FTransaction::FWholeObjectData::CaptureInverse() -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		auto* Object = Target.Get();
		if (!Object)
		{
			if (Target.GetReferenceType() == FPersistentObjectRef::EReferenceType::RootObject)
				throw std::runtime_error("Transaction inverse capture target is unavailable.");
			SerializedObjectFlip.reset();
			return;
		}
		const auto& Policy = SerializedObject ? SerializedObject : SerializedObjectFlip;
		auto State = Capture(*Object, Policy ? &*Policy : nullptr);
		if (!State) throw std::runtime_error(State.error());
		if (Policy && !Policy->HasSameSchema(*State)) throw std::runtime_error("Transaction serialized field schema changed.");
		// Preserve the lifecycle transition recorded at finalization.
		if (SerializedObjectFlip)
			State->Observation.ObjectInfo.bIsPendingKill = SerializedObjectFlip->Observation.ObjectInfo.bIsPendingKill;
		SerializedObjectFlip = std::move(*State);
	}

	auto FTransaction::FWholeObjectData::Apply() -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		auto* Object = Target.Get();
		if (!Object && Target.GetReferenceType() == FPersistentObjectRef::EReferenceType::RootObject)
			throw std::runtime_error("Transaction restore target is unavailable.");
		if (Object && SerializedObject)
			LoadSerializedObject(*Object, SerializedObject->Observation);
		SerializedObject.swap(SerializedObjectFlip);
	}

	static void DispatchObjectEvent(DObject& Object, FTransactionObjectEvent Event,
		const ITransactionObjectAnnotation* Original, const ITransactionObjectAnnotation* LastSnapshot = nullptr)
	{
		std::unordered_map<DObject*, FTransactionObjectChange> Changes;
		if (Event.Annotation)
		{
			Event.Annotation->ComputeAdditionalObjectChanges(Original, Changes);
			if (LastSnapshot && LastSnapshot != Original)
				Event.Annotation->ComputeAdditionalObjectChanges(LastSnapshot, Changes);
		}
		// The primary or another listener can retire a component before its turn.
		std::vector<std::pair<FWeakObjectPtr, FTransactionObjectChange>> Recipients;
		for (auto& [Target, Change] : Changes)
			if (IsValid(Target)) Recipients.emplace_back(FWeakObjectPtr(Target), std::move(Change));
		Object.PostTransacted(Event);
		for (auto& [Target, Change] : Recipients)
			if (auto* Live = Target.Get())
				Live->PostTransacted({Event.TransactionId, Event.OperationId, Event.Type, std::move(Change), {},
					ETransactionObjectChangeCreatedBy::TransactionAnnotation});
	}

	auto FTransaction::FWholeObjectData::NotifyObject(FTransactionId TransactionId, uint64 OperationId,
		ETransactionObjectEventType Type, const std::shared_ptr<ITransactionObjectAnnotation>& CurrentAnnotation,
		const ITransactionObjectAnnotation* SnapshotAnnotation, std::span<const FName> SnapshotChanges) const
		-> FTransactionCaptureResult
	{
		if (!FinalizedChange && !CurrentAnnotation && SnapshotChanges.empty()) return {};
		auto* Object = Target.Get();
		if (!Object || !SerializedObject) return {};
		const auto& Baseline = SerializedObject;
		FTransactionObjectChange Change = FinalizedChange.value_or(FTransactionObjectChange{});
		for (FName Name : SnapshotChanges)
			if (!std::ranges::contains(Change.ChangedProperties, Name)) Change.ChangedProperties.push_back(Name);
		static_cast<FTransactionObjectId&>(Change) = Baseline->Observation.ObjectInfo.Identity;
		Change.OriginalFlags = Baseline->Observation.ObjectInfo.OriginalFlags;
		if (Type == ETransactionObjectEventType::UndoRedo && Change.bHasPendingKillChange && !Object->IsGarbage())
		{
			auto Live = DiffUtil::GetDiffableObject(*Object, &Baseline->Observation);
			if (!Live) return std::unexpected(Live.error());
			FDiffableObject Dead{.ObjectInfo = Baseline->Observation.ObjectInfo};
			Dead.ObjectInfo.bIsPendingKill = true;
			auto Diff = DiffUtil::GenerateObjectDiff(Dead, *Live);
			if (!Diff) return std::unexpected(Diff.error());
			Change = std::move(*Diff);
		}
		Object = Target.Get();
		if (!Object) return std::unexpected("Transaction event target became unavailable.");
		DispatchObjectEvent(*Object, {TransactionId, OperationId, Type, std::move(Change), CurrentAnnotation},
			Baseline->Annotation.get(), SnapshotAnnotation);
		return {};
	}

	auto FTransaction::FWholeObjectData::Snapshot(FTransactionId TransactionId, uint64 OperationId,
		std::span<const FProperty* const> Properties) -> FTransactionCaptureResult
	{
		if (bFinalized) return {};
		auto* Object = Target.Get();
		if (!Object || !SerializedObject) return std::unexpected("Transaction snapshot baseline is unavailable.");
		for (const auto* Property : Properties)
			if (!Property || Object->GetClass()->FindPropertyByName(Property->NamePrivate) != Property) return {};

		if (Properties.empty()) SnapshotProperties.clear();
		else if (!LastSnapshot || !SnapshotProperties.empty())
		{
			for (const auto* Property : Properties)
				if (!std::ranges::contains(SnapshotProperties, Property->NamePrivate))
					SnapshotProperties.push_back(Property->NamePrivate);
		}

		auto Current = Capture(*Object, &*SerializedObject, LastSnapshot.get(), SnapshotProperties);
		if (!Current) return std::unexpected(Current.error());
		const auto& Previous = LastSnapshot ? *LastSnapshot : *SerializedObject;
		auto Changes = DiffUtil::DiffSnapshotProperties(Previous.Observation, Current->Observation);
		if (!Changes) return std::unexpected(Changes.error());
		const auto& Original = Previous.Observation.ObjectInfo;
		FTransactionObjectChange Change(Original.Identity, Original.OriginalFlags);
		Change.ChangedProperties = std::move(*Changes);
		auto Annotation = Current->Annotation;
		auto OriginalAnnotation = Previous.Annotation;
		LastSnapshot = std::make_shared<FSerializedObject>(std::move(*Current));
		Object = Target.Get();
		if (!Object) return std::unexpected("Transaction snapshot target became unavailable.");
		if (Change.HasChanges() || Annotation)
			DispatchObjectEvent(*Object, {TransactionId, OperationId, ETransactionObjectEventType::Snapshot,
				std::move(Change), std::move(Annotation)}, OriginalAnnotation.get());
		return {};
	}

	auto FTransaction::FWholeObjectData::AddReferencedObjects(FReferenceCollector& Collector) -> void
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
		if (LastSnapshot)
		{
			size_t Bytes = 0;
			if (!LastSnapshot->TryGetAllocatedSize(Bytes) || !Add(sizeof(FSerializedObject)) || !Add(Bytes)) return false;
		}
		if (SnapshotProperties.capacity() > std::numeric_limits<size_t>::max() / sizeof(FName)
			|| !Add(SnapshotProperties.capacity() * sizeof(FName))) return false;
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
