#include "DObject/ReferencerInformation.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/Function.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "GCReferenceSchema.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	auto FindObjectReferencers(DObject* Object, std::span<DObject* const> DeletionRoots,
		FReferencerInformationList& Out, std::span<const TStrongObjectPtr<DObject>* const> RetainedByModel) -> bool
	{
		CheckGameThread();
		Out = {};
		auto Inside = [](DObject* Value, DObject* Root) {
			for (; Value; Value = Value->GetOuter()) if (Value == Root) return true;
			return false;
		};
		class FCollector final : public FReferenceCollector
		{
		public:
			explicit FCollector(DObject* InTarget) : Target(InTarget) {}
			auto AddReferencedObject(DObject*& Value) -> void override
			{
				if (IncludePackageOwner && Cast<DPackage>(Value) && Target->GetPackage() == Value) { ++Count; return; }
				for (auto* Current = Value; Current; Current = Current->GetOuter())
					if (Current == Target) { ++Count; break; }
			}
			DObject* Target;
			int32 Count = 0;
			bool IncludePackageOwner = false;
		} Collector(Object);
		FReferencerInformation Info;
		const std::function<void(FProperty*)> RecordMember = [&](FProperty* Property) {
			if (!Collector.Count) return;
			Info.ReferencingProperties.push_back(Property);
			Info.TotalReferences += std::exchange(Collector.Count, 0);
		};
		bool Native = false;
		const auto Objects = GDObjectArray.GetAll(EObjectQueryScope::LiveOnly);
		for (auto* Owner : Objects)
		{
			if (!IsValid(Owner)) continue;
			if (Inside(Owner, Object) || (Cast<DPackage>(Owner) && Inside(Object, Owner)))
			{
				uint32 Excluded = 0;
				std::unordered_set<const TStrongObjectPtr<DObject>*> Seen;
				for (const auto* Root : RetainedByModel)
					if (Root && Seen.insert(Root).second && Root->Get() == Owner) ++Excluded;
				Native |= GDObjectArray.GetStrongReferenceCount(Owner) > Excluded;
			}
			// Package exports are ownership. Only custom collectors can contribute
			// additional references that have no corresponding reflected member.
			const auto* Class = Owner->GetClass();
			int32 CustomCount = 0;
			if (!Cast<DPackage>(Owner) && (!Class || !Class->UsesDefaultReferenceCollector(*Owner)))
			{
				Owner->AddReferencedObjects(Collector);
				CustomCount = std::exchange(Collector.Count, 0);
				if (!CustomCount) continue;
			}
			Private::FGCReferenceSchemaRegistry::VisitMembers(*Owner, Collector, RecordMember);
			if (CustomCount) Info.TotalReferences = CustomCount;
			if (!Info.TotalReferences) continue;
			Info.Referencer = FWeakObjectPtr(Owner);
			const bool Internal = std::ranges::any_of(DeletionRoots, [&](auto* Root) { return Inside(Owner, Root); });
			(Internal ? Out.InternalReferences : Out.ExternalReferences).push_back(std::move(Info));
			Info = {};
		}
		Collector.IncludePackageOwner = true;
		Private::AddFunctionParameterReferences(Collector);
		return Native || Collector.Count != 0;
	}
}
