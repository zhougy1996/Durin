#include "DObject/ReferencerInformation.h"
#include "DObject/Class.h"
#include "DObject/DObjectArray.h"
#include "DObject/Function.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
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
				if (IncludePackageOwner && Cast<DPackage>(Value) && Target->GetPackage() == Value)
				{
					++Info.TotalReferences;
					return;
				}
				for (auto* Current = Value; Current; Current = Current->GetOuter())
				{
					if (Current != Target) continue;
					++Info.TotalReferences;
					const auto* Property = GetReferencingProperty();
					if (Property && !std::ranges::contains(Info.ReferencingProperties, Property))
						Info.ReferencingProperties.push_back(Property);
					return;
				}
			}
			DObject* Target;
			FReferencerInformation Info;
			bool IncludePackageOwner = false;
		} Collector(Object);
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
			Owner->AddReferencedObjects(Collector);
			auto& Info = Collector.Info;
			if (!Info.TotalReferences) continue;
			Info.Referencer = FWeakObjectPtr(Owner);
			const bool Internal = std::ranges::any_of(DeletionRoots, [&](auto* Root) { return Inside(Owner, Root); });
			(Internal ? Out.InternalReferences : Out.ExternalReferences).push_back(std::move(Info));
			Info = {};
		}
		Collector.IncludePackageOwner = true;
		Private::AddFunctionParameterReferences(Collector);
		return Native || Collector.Info.TotalReferences != 0;
	}
}
