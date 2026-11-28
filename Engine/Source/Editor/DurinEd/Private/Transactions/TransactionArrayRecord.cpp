#include "Transactions/Transactor.h"

#include "DObject/Class.h"
#include "DObject/ContainerOps.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/ObjectGraphReplacement.h"

namespace Durin
{
	namespace
	{
		auto ResolveTransactionArray(const FTransactionArrayCapture& Request, void** OutParent) -> void*
		{
			if (!Request.Object || !Request.Member || !Request.Object->GetClass()
				|| Request.Member->GetKind() != DurinCodeGen::EPropertyGenFlags::Array
				|| Request.MemberIndex >= Request.Member->GetArrayDim()) return nullptr;
			DStructBase* Type = Request.Object->GetClass();
			void* Container = Request.Object;
			for (const auto* Property : Request.StructPath)
			{
				if (!Property || Type->FindPropertyByName(Property->NamePrivate) != Property || Property->GetArrayDim() != 1
					|| Property->HasAnyPropertyFlags(EPropertyFlags::NonTransactional | EPropertyFlags::Deprecated)
					|| Property->GetKind() != DurinCodeGen::EPropertyGenFlags::Struct) return nullptr;
				Container = Property->GetValuePtr(Container);
				Type = static_cast<const FStructProperty*>(Property)->GetStruct();
				if (!Type) return nullptr;
			}
			if (Type->FindPropertyByName(Request.Member->NamePrivate) != Request.Member
				|| Request.Member->HasAnyPropertyFlags(EPropertyFlags::NonTransactional | EPropertyFlags::Deprecated)) return nullptr;
			if (Request.Companion && (Request.Companion == Request.Member || Request.Companion->GetArrayDim() != 1
				|| Type->FindPropertyByName(Request.Companion->NamePrivate) != Request.Companion
				|| Request.Companion->HasAnyPropertyFlags(EPropertyFlags::NonTransactional | EPropertyFlags::Deprecated))) return nullptr;
			if (OutParent) *OutParent = Container;
			return Request.Member->GetValuePtr(Container, Request.MemberIndex);
		}
	}

	auto FTransaction::FArrayData::Capture(const FTransactionArrayCapture& Request, uint64 HistoryId)
		-> std::expected<FTransaction::FArrayData, std::string>
	{
		if (!Request.Object || !CanTransactObject(*Request.Object) || !Request.Member
			|| Request.Member->GetKind() != DurinCodeGen::EPropertyGenFlags::Array)
			return std::unexpected("Array capture requires a live reflected array member.");
		const auto* Property = static_cast<const FArrayProperty*>(Request.Member);
		if (Request.MemberIndex >= Property->GetArrayDim()
			|| Property->HasAnyPropertyFlags(EPropertyFlags::NonTransactional | EPropertyFlags::Deprecated)
			|| !Property->HasArrayOps() || !IsValidArrayOps(&Property->GetOps())
			|| !Property->GetInner() || Property->GetInner()->GetOffset() != 0
			|| !Property->HasCapability(EArrayOpsFlags::Count | EArrayOpsFlags::RandomAccess | EArrayOpsFlags::DefaultGrow | EArrayOpsFlags::DetachedStorage)
			|| !Property->GetOps().Splice || !Property->GetOps().Resize)
			return std::unexpected("The array requires an explicit whole-object snapshot fallback.");
		if (auto Valid = ValidatePropertyValueSnapshotType(Property->GetInner(), true); !Valid)
			return std::unexpected(ToString(Valid.error()));
		if (Request.Operation == ETransactionArrayOperation::Replace && !Property->GetInner()->CanCopyAssignValue())
			return std::unexpected("Array value replacement requires a copyable omitted-field baseline.");
		FTransaction::FArrayData Result;
		Result.Target = FPersistentObjectRef(Request.Object);
		Result.Class = FPersistentObjectRef(Request.Object->GetClass());
		Result.Member = Property;
		Result.StructPath.assign(Request.StructPath.begin(), Request.StructPath.end());
		Result.MemberIndex = Request.MemberIndex;
		Result.Index = Request.Index;
		Result.Count = Request.Count;
		Result.Operation = Request.Operation;
		Result.bChangesOrder = Request.bChangesOrder;
		Result.Companion = Request.Companion;
		if (Result.Companion)
			if (auto Valid = ValidatePropertyValueSnapshotType(Result.Companion, true); !Valid)
				return std::unexpected(ToString(Valid.error()));
		if (Result.Operation < ETransactionArrayOperation::Remove || Result.Operation > ETransactionArrayOperation::Insert) return std::unexpected("Invalid array transaction operation.");
		const auto& Ops = Property->GetOps();
		const auto* Container = Result.ResolveContainer();
		if (!Container) return std::unexpected("Array reflected member path is invalid.");
		const auto Num = Ops.Num(Container);
		if (Request.Index > Num || (Result.Operation != ETransactionArrayOperation::Insert && Request.Count > Num - Request.Index)
			|| (Result.Operation == ETransactionArrayOperation::Insert && Request.Count > std::numeric_limits<size_t>::max() - Num))
			return std::unexpected("Array transaction range is out of bounds.");
		auto Captured = Result.CaptureRange(Result.Operation == ETransactionArrayOperation::Insert ? 0 : Request.Count);
		if (!Captured) return std::unexpected(Captured.error());
		Result.Data = std::move(*Captured);
		Result.ReadTopologyRevision = Request.ReadTopologyRevision;
		Result.HistoryId = HistoryId;
		if (Result.ReadTopologyRevision) Result.TopologyRevision = Result.ReadTopologyRevision(*Request.Object, HistoryId);
		return Result;
	}

	auto FTransaction::FArrayData::HasExpired() const noexcept -> bool
	{
		const auto* Object = Target.Get();
		return ReadTopologyRevision && Object && Object->GetClass() == Class.Resolve()
			&& ReadTopologyRevision(*Object, HistoryId) != TopologyRevision;
	}

	auto FTransaction::FArrayData::ResolveContainer(void** OutParent) const -> void*
	{
		auto* Object = Target.Get();
		if (!Object || Object->GetClass() != Class.Resolve()) return nullptr;
		return ResolveTransactionArray({.Object = Object, .Member = Member, .StructPath = StructPath,
			.MemberIndex = MemberIndex, .Companion = Companion}, OutParent);
	}

	auto FTransaction::FArrayData::Validate() const -> FTransactionCaptureResult
	{
		auto* Object = Target.Get();
		if (!Object || (!Object->IsGarbage() && !CanTransactObject(*Object)) || !ResolveContainer())
			return std::unexpected("Array transaction owner or reflected schema is unavailable.");
		for (const auto& Element : Data)
			for (const auto& Reference : Element.HardReferences)
				if (!Reference.IsNull() && !Reference.Get()) return std::unexpected("Array transaction reference is unavailable.");
		return {};
	}

	auto FTransaction::FArrayData::ValidateSourceRange() const -> FTransactionCaptureResult
	{
		const auto* Container = ResolveContainer();
		if (!Container) return std::unexpected("Array replay container is unavailable.");
		const auto Size = Member->GetOps().Num(Container);
		if (Index > Size || (Operation != ETransactionArrayOperation::Remove && Count > Size - Index))
			return std::unexpected("Array replay range is out of bounds.");
		return {};
	}

	auto FTransaction::FArrayData::CaptureRange(size_t Num) const -> std::expected<std::vector<FElement>, std::string>
	{
		if (Num == 0 && !Companion) return std::vector<FElement>{};
		const auto& Ops = Member->GetOps();
		void* Parent = nullptr;
		const void* Container = ResolveContainer(&Parent);
		if (!Container) return std::unexpected("Array replay container is unavailable.");
		const auto Size = Ops.Num(Container);
		if (Index > Size || Num > Size - Index) return std::unexpected("Array replay range is out of bounds.");
		std::vector<FElement> Result;
		Result.reserve(Num + (Companion ? 1 : 0));
		auto CaptureValue = [&](const FProperty* Property, const void* Value) -> FTransactionCaptureResult {
			FPropertyValueSnapshotPayload Payload;
			if (auto Captured = CapturePropertyValuePayload(Property, Value, 0, Payload, true); !Captured)
				return std::unexpected(ToString(Captured.error()));
			FElement Captured{.Payload = std::move(Payload)};
			Captured.HardReferences.reserve(Captured.Payload.GetReferencedObjectKeys().size());
			for (auto Key : Captured.Payload.GetReferencedObjectKeys())
			{
				auto* Object = ResolveObjectKey(Key);
				if (!Object) return std::unexpected("Array capture contains an unavailable hard reference.");
				Captured.HardReferences.emplace_back(Object);
			}
			Result.push_back(std::move(Captured));
			return {};
		};
		for (size_t Offset = 0; Offset < Num; ++Offset)
		{
			const void* Element = nullptr;
			if (Ops.GetConstAt(Container, Index + Offset, &Element) != EContainerOpResult::Success)
				return std::unexpected("Array element lookup failed.");
			if (auto Captured = CaptureValue(Member->GetInner(), Element); !Captured)
				return std::unexpected(Captured.error());
		}
		if (Companion)
			if (auto Captured = CaptureValue(Companion, Parent); !Captured)
				return std::unexpected(Captured.error());
		return Result;
	}

	auto FTransaction::FArrayData::Apply(EPropertyChangeOrigin Origin) -> void
	{
		if (auto Valid = ValidateSourceRange(); !Valid) throw std::runtime_error(Valid.error());
		const auto& Ops = Member->GetOps();
		const size_t RemoveCount = Operation == ETransactionArrayOperation::Remove ? 0 : Count;
		auto Inverse = CaptureRange(RemoveCount);
		if (!Inverse) throw std::runtime_error(Inverse.error());
		void* Parent = nullptr;
		auto* Container = ResolveContainer(&Parent);
		const size_t RestoreCount = Data.size() - (Companion ? 1 : 0);
		FDetachedContainerStorage Detached;
		if (Detached.Create(Ops) != EContainerOpResult::Success) throw std::runtime_error("Array replay range allocation failed.");
		if (Ops.Resize(Detached.Get(), RestoreCount) != EContainerOpResult::Success)
			throw std::runtime_error("Array replay range construction failed.");
		for (size_t Offset = 0; Offset < RestoreCount; ++Offset)
		{
			void* Element = nullptr;
			if (Ops.GetMutableAt(Detached.Get(), Offset, &Element) != EContainerOpResult::Success)
				throw std::runtime_error("Array replay element lookup failed.");
			if (Operation == ETransactionArrayOperation::Replace)
			{
				const void* Current = nullptr;
				if (Ops.GetConstAt(Container, Index + Offset, &Current) != EContainerOpResult::Success)
					throw std::runtime_error("Array replacement baseline is unavailable.");
				if (auto Copied = Member->GetInner()->CopyAssignValue(Element, Current); !Copied)
					throw std::runtime_error(ToString(Copied.error()));
			}
			const auto& Stored = Data[Offset];
			auto Resolved = Stored.Payload.WithResolvedReferences(Stored.HardReferences);
			if (!Resolved) throw std::runtime_error(Resolved.error());
			if (auto Restored = RestorePropertyValuePayload(Member->GetInner(), Element, 0, *Resolved, Operation == ETransactionArrayOperation::Replace); !Restored)
				throw std::runtime_error(ToString(Restored.error()));
		}
		if (Ops.Splice(Container, Index, RemoveCount, Detached.Get()) != EContainerOpResult::Success)
			throw std::runtime_error("Array replay splice rejected the range.");
		if (Companion)
		{
			const auto& Stored = Data.back();
			auto Resolved = Stored.Payload.WithResolvedReferences(Stored.HardReferences);
			if (!Resolved) throw std::runtime_error(Resolved.error());
			if (auto Restored = RestorePropertyValuePayload(Companion, Parent, 0, *Resolved, true); !Restored)
				throw std::runtime_error(ToString(Restored.error()));
		}

		const auto AppliedOperation = Operation;
		Operation = static_cast<ETransactionArrayOperation>(-static_cast<int8>(Operation));
		Data = std::move(*Inverse);
		auto* Object = Target.Get();
		std::vector<FPropertyPathSegment> Path;
		Path.reserve(StructPath.size() + 2);
		for (const auto* Parent : StructPath) Path.push_back({Parent});
		Path.push_back({Member, EPropertyPathSelector::ArrayIndex, Index});
		const auto* Leaf = AppliedOperation == ETransactionArrayOperation::Replace && !bChangesOrder ? Member->GetInner() : Member;
		if (Leaf != Member) Path.push_back({Leaf});
		Object->PostEditChangeProperty({.MemberProperty = Path.front().Property, .LeafProperty = Leaf, .Path = Path,
			.ChangeType = AppliedOperation == ETransactionArrayOperation::Replace ? EPropertyChangeType::ValueSet
				: AppliedOperation == ETransactionArrayOperation::Insert ? EPropertyChangeType::ArrayRemove : EPropertyChangeType::ArrayAdd,
			.Origin = Origin});
		Object->MarkPackageDirty();
	}

	auto FTransaction::FArrayData::AddReferencedObjects(FReferenceCollector& Collector) const -> void
	{
		Target.AddReferencedObjects(Collector);
		Class.AddReferencedObjects(Collector);
		for (const auto& Element : Data)
			for (const auto& Reference : Element.HardReferences) Reference.AddReferencedObjects(Collector);
	}

	auto FTransaction::FArrayData::TryGetAllocatedSize(size_t& OutBytes) const -> bool
	{
		OutBytes = 0;
		auto Add = [&](size_t Bytes) {
			if (Bytes > std::numeric_limits<size_t>::max() - OutBytes) return false;
			OutBytes += Bytes;
			return true;
		};
		if (!Add(Target.GetAllocatedSize()) || !Add(Class.GetAllocatedSize())
			|| !Add(StructPath.capacity() * sizeof(const FProperty*)) || !Add(Data.capacity() * sizeof(FElement))) return false;
		for (const auto& Element : Data)
		{
			size_t Bytes = 0;
			if (!Element.Payload.TryGetAllocatedSize(Bytes) || !Add(Bytes)
				|| !Add(Element.HardReferences.capacity() * sizeof(FPersistentObjectRef))) return false;
			for (const auto& Reference : Element.HardReferences) if (!Add(Reference.GetAllocatedSize())) return false;
		}
		return true;
	}

	auto FTransaction::FArrayData::HasReplacementReferences(const FObjectReplacementMap& Map) const -> bool
	{
		if (Map.Find(Target.Get()) || Map.Find(Class.Resolve())) return true;
		for (const auto& Element : Data)
		{
			if (Element.Payload.HasReplacementReferences(Map)) return true;
			for (const auto& Reference : Element.HardReferences)
				if (Map.Find(Reference.Resolve())) return true;
		}
		return false;
	}

	auto FTransaction::FArrayData::Reinstance(const FObjectReplacementMap& Map) -> FTransactionCaptureResult
	{
		if (Map.Find(Class.Resolve())) return std::unexpected("Array history cannot migrate reflected class descriptors.");
		auto Rebound = Target.CreateReplacement(Map);
		if (!Rebound) return std::unexpected(Rebound.error());
		Target = std::move(*Rebound);
		for (auto& Element : Data)
		{
			auto Resolved = Element.Payload.WithResolvedReferences(Element.HardReferences);
			if (!Resolved) return std::unexpected(Resolved.error());
			auto Replaced = Resolved->CreateReplacement(Map);
			if (!Replaced) return std::unexpected(Replaced.error());
			Element.Payload = std::move(*Replaced);
			for (auto& Reference : Element.HardReferences)
			{
				auto ReboundReference = Reference.CreateReplacement(Map);
				if (!ReboundReference) return std::unexpected(ReboundReference.error());
				Reference = std::move(*ReboundReference);
			}
		}
		return Validate();
	}
}
