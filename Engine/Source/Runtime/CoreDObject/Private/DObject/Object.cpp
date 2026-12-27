#include "DObject/Object.h"
#include "DObject/ObjectDelegates.h"
#include "DObject/SoftObjectPathServices.h"
#include "Misc/ITransaction.h"

#include "DObject/Archive.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/DObjectArray.h"
#include "DObject/Class.h"
#include "DObject/ObjectLifecycle.h"
#include "GCReferenceSchema.h"
#include "ObjectDestruction.h"
#include "DObject/Package.h"
#include "DObject/PropertyChange.h"
#include "DObject/Property.h"
#include "DObject/TransactionObjectReference.h"
#include "DObject/TransactionObjectEvent.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"
#include "DeferredRegistry.h"
#include "Logging/LogMacros.h"

namespace Durin
{
	auto DObject::BeginCacheForCookedPlatformData(const ITargetPlatform*) -> void {}
	auto DObject::IsCachedCookedPlatformDataLoaded(const ITargetPlatform* Target) -> bool
	{ auto Data = GetCachedCookedPlatformData(Target); return !Data || Data->Poll(); }
	auto DObject::ClearCachedCookedPlatformData(const ITargetPlatform* Target) -> void
	{
		auto Data = GetCachedCookedPlatformData(Target);
		if (!Data) return;
		Data->Cancel();
		Data->Wait();
		CookedPlatformDataCache.erase(Target);
	}
	auto DObject::ClearAllCachedCookedPlatformData() -> void
	{
		for (const auto& [Target, Data] : CookedPlatformDataCache) Data->Cancel();
		for (const auto& [Target, Data] : CookedPlatformDataCache) Data->Wait();
		CookedPlatformDataCache.clear();
	}
	auto DObject::WillNeverCacheCookedPlatformDataAgain() -> void { ClearAllCachedCookedPlatformData(); }
	auto DObject::SetCookedPlatformData(const ITargetPlatform* Target, std::shared_ptr<ICookedPlatformData> Data) -> bool
	{ return Target && Data && CookedPlatformDataCache.emplace(Target, std::move(Data)).second; }
	auto DObject::GetCachedCookedPlatformData(const ITargetPlatform* Target) const -> std::shared_ptr<ICookedPlatformData>
	{
		const auto Found = CookedPlatformDataCache.find(Target);
		return Found == CookedPlatformDataCache.end() ? nullptr : Found->second;
	}
	auto DObject::IsEditorOnly() const -> bool { return false; }
	auto DObject::NeedsLoadForTargetPlatform(const ITargetPlatform*) const -> bool { return true; }
	auto DObject::OnCookEvent(ECookEvent, FObjectCookContext&) const -> void {}
	auto DObject::PreSave(FObjectPreSaveContext&) -> void {}
	auto DObject::AppendToClassSchema(FObjectCookContext&) -> void {}
	auto IsObjectIncludedForCook(const DObject* Object, const ITargetPlatform* Target, const DObject* StopBefore) -> bool
	{
		if (!Object) return false;
		for (auto* Current = Object; Current && Current != StopBefore; Current = Current->GetOuter())
			if (Current->IsTemplateObject() || Current->HasAnyObjectFlags(EObjectFlags::Transient)
				|| Current->IsEditorOnly() || !Current->NeedsLoadForTargetPlatform(Target)) return false;
		return true;
	}
	struct FPendingRegistrantInfo
	{
		std::string Name;
		std::string PackageName;
		FClassRegisterFunc StaticClassFn;

		FPendingRegistrantInfo(FClassRegisterFunc InStaticClassFn, const char* InPackageName, const char* InName)
			// Registration is intentionally deferred, so these names must not borrow
			// caller buffers that may disappear before DObjectForceRegistration runs.
			: Name(InName ? InName : "")
			, PackageName(InPackageName ? InPackageName : "")
			, StaticClassFn(InStaticClassFn)
		{
		}

		static auto GetMap() -> std::unordered_map<DObject*, FPendingRegistrantInfo>&
		{
			static std::unordered_map<DObject*, FPendingRegistrantInfo> PendingRegistrantInfo;
			return PendingRegistrantInfo;
		}
	};

	struct FPendingRegistrant
	{
		DObject* Object;
		FPendingRegistrant* NextAutoRegister;

		FPendingRegistrant(DObject* InObject)
			: Object(InObject)
			, NextAutoRegister(nullptr)
		{
		}
	};

	static FPendingRegistrant* GFirstPendingRegistrant = nullptr;
	static FPendingRegistrant* GLastPendingRegistrant = nullptr;

	FClassRegistrationInfo Z_Registration_Info_DClass_DObject;

	struct Z_Construct_DClass_DObject_Statics
	{
		static DClass* Construct()
		{
			DClass* Class = DObject::StaticClass();
			DObjectForceRegistration(Class);
			DObject::IntrinsicClassInit(Class);
			return Class;
		}
	};

	void DObject::IntrinsicClassInit(DClass* Class)
	{
		(void)Class;
	}

	COREDOBJECT_API DClass* DObject::GetPrivateStaticClass()
	{
		if (!Z_Registration_Info_DClass_DObject.InnerSingleton)
		{
			GetPrivateStaticClassBody(
				STR(""),
				STR("DObject"),
				Z_Registration_Info_DClass_DObject.InnerSingleton,
				nullptr,
				sizeof(DObject),
				alignof(DObject),
				EClassFlags::Intrinsic,
				(DClass::ClassConstructorType)InternalConstructor<DObject>,
				nullptr
			);
		}
		return Z_Registration_Info_DClass_DObject.InnerSingleton;
	}

	static FClassRegisterCompiledInInfo Z_AutoRegister_DObject(
		&::Durin::Z_Construct_DClass_DObject,
		&DObject::StaticClass,
		STR("DObject"),
		&Z_Registration_Info_DClass_DObject
	);

	DObject::DObject()
	{
	}

	DObject::DObject(const FObjectInitializer& ObjectInitializer)
		: NamePrivate(ObjectInitializer.Name)
		, ObjectFlags(ObjectInitializer.Flags
			| (ObjectInitializer.Purpose == EObjectConstructionPurpose::ClassDefaultObject
			? EObjectFlags::ClassDefaultObject | EObjectFlags::Transient
			: ObjectInitializer.Purpose == EObjectConstructionPurpose::ClassDefaultSubobject
				? EObjectFlags::DefaultSubobject | EObjectFlags::Transient
				: ObjectInitializer.Purpose == EObjectConstructionPurpose::Generated
					? EObjectFlags::Transient
				: EObjectFlags::NoFlags))
		, ConstructionPurpose(ObjectInitializer.Purpose)
		, OuterPrivate(ObjectInitializer.Outer)
		, ClassPrivate(ObjectInitializer.Class)
	{
		if (OuterPrivate && OuterPrivate->HasAnyObjectFlags(EObjectFlags::Transactional))
			ObjectFlags |= EObjectFlags::Transactional;
	}

	DObject::DObject(EStaticConstructor, EObjectFlags InFlags)
		: ObjectFlags(InFlags)
	{
	}

	auto DObject::SetTransient(bool bTransient) -> void
	{
		if (HasAnyObjectFlags(EObjectFlags::Transient) == bTransient) return;
		if (!bTransient && IsMapAsset())
			if (const auto* Package = Cast<DPackage>(OuterPrivate); Package && Package->ContainsMap()) return;
		if (bTransient) ObjectFlags |= EObjectFlags::Transient;
		else ObjectFlags &= ~EObjectFlags::Transient;
		UpdateTopLevelAssetRegistration();
	}

	auto DObject::UpdateTopLevelAssetRegistration(bool bNotifyRegistration) -> void
	{
		auto* Package = Cast<DPackage>(GetOuter());
		const bool bExport = Package && Package->IsAssetPackage() && !IsTemplateObject()
			&& !HasAnyObjectFlags(EObjectFlags::Transient);
		if (IsGarbage())
		{
			// ClearGarbage restores membership at the identity reached during replay.
			if (bExport) SetInternalFlags(EObjectInternalFlags::WasRegisteredTopLevelAsset);
			else ClearInternalFlags(EObjectInternalFlags::WasRegisteredTopLevelAsset);
		}
		else if (bExport) require(Package->RegisterTopLevelAsset(this, bNotifyRegistration));
		else if (Package && Package->IsAssetPackage()) Package->UnregisterTopLevelAsset(this);
	}

	auto DObject::Rename(FName Name, DObject* NewOuter, ERenameFlags Flags) -> bool
	{
		CheckGameThread();
		if (IsTemplateObject()) return false;
		if (NewOuter)
		{
			if (IsGarbage() || NewOuter->IsGarbage() || Cast<DPackage>(this)) return false;
			for (auto* Parent = NewOuter; Parent; Parent = Parent->GetOuter()) if (Parent == this) return false;
			if (const auto* Package = Cast<DPackage>(NewOuter); Package && Package->IsGraphPrivate()) return false;
		}
		auto* Destination = NewOuter ? NewOuter : OuterPrivate;
		if (Name.IsNone())
		{
			if (Destination != OuterPrivate && GDObjectArray.IsObjectNameAvailable(Destination, NamePrivate, this))
				Name = NamePrivate;
			else if (auto* Root = Cast<DPackage>(this); Root && !Destination)
				Name = MakeUniqueObjectName(nullptr, GetClass(), Root->IsAssetPackage() ? NamePrivate : FName("/Temp/Package"));
			else Name = MakeUniqueObjectName(Destination, GetClass());
		}
		if (Destination == OuterPrivate && Name.ToString() == NamePrivate.ToString()) return true;
		if (!GDObjectArray.IsObjectNameAvailable(Destination, Name, this)) return false;
		auto* OldPackage = GetPackage();
		if (!LowLevelRename(Name, Destination)) return false;
		if (!EnumHasAnyFlags(Flags, ERenameFlags::DoNotDirty))
		{
			if (NewOuter && OldPackage) OldPackage->MarkDirty();
			if (!NewOuter || GetPackage() != OldPackage) MarkPackageDirty();
		}
		return true;
	}

	auto DObject::LowLevelRename(FName Name, DObject* Outer) -> bool
	{
		if (HasAnyInternalFlags(EObjectInternalFlags::Unreachable)
			|| (Outer && Outer->HasAnyInternalFlags(EObjectInternalFlags::Unreachable))) return false;
		if (!Outer) Outer = OuterPrivate;
		if (!Outer)
			if (auto* Root = Cast<DPackage>(this)) return Root->RenameRoot(Name);
		if (Outer != OuterPrivate && IsMapAsset() && !HasAnyObjectFlags(EObjectFlags::Transient))
			if (const auto* Package = Cast<DPackage>(Outer); Package && Package->ContainsMap()) return false;
		auto* PreviousPackage = GetPackage();
		if (auto* Previous = Cast<DPackage>(OuterPrivate); Previous && Previous->IsAssetPackage())
			Previous->UnregisterTopLevelAsset(this);
		GDObjectArray.UpdateObjectIdentity(this, Outer, Name);
		// Publish the completed rename after registration, including dependent redirectors.
		UpdateTopLevelAssetRegistration(false);
		Private::InvalidateSoftObjectCaches();
		const auto IsPublicAssetPackage = [](const DPackage* Package) {
			return Package && Package->IsAssetPackage() && !Package->IsGraphPrivate();
		};
		if (IsPublicAssetPackage(PreviousPackage) || IsPublicAssetPackage(GetPackage()))
			Private::NotifyAssetPackageChanged();
		return true;
	}

	auto DObject::RestoreTransactionMetadata(FName Name, DObject* Outer, bool bWasTransient) -> void
	{
		CheckGameThread();
		if (NamePrivate != Name || OuterPrivate != Outer)
		{
			if (auto* Occupant = GDObjectArray.FindObjectWithOuter(Outer, Name, this))
			{
				if (Occupant->IsTemplateObject() || !Occupant->LowLevelRename(
					MakeUniqueObjectName(Outer, Occupant->GetClass(), Name), Outer))
					throw std::runtime_error(std::format("Cannot displace '{}' while restoring transaction identity.", Occupant->GetObjectPath()));
			}
			if (!LowLevelRename(Name, Outer))
				throw std::runtime_error(std::format("Cannot restore object name '{}'.", Name.ToString()));
		}
		SetTransient(bWasTransient);
	}


	auto DObject::Register(FClassRegisterFunc InStaticClassFn, const char* InPackageName, const char* InName) -> void
	{
		// Add FPendingRegistrantInfo
		FPendingRegistrantInfo::GetMap().emplace(this, FPendingRegistrantInfo(InStaticClassFn, InPackageName, InName));

		// Add FPendingRegistrant to the linked list
		FPendingRegistrant* NewRegistrant = new FPendingRegistrant(this);
		if (GLastPendingRegistrant)
		{
			GLastPendingRegistrant->NextAutoRegister = NewRegistrant;
		}
		else
		{
			GFirstPendingRegistrant = NewRegistrant;
		}
		GLastPendingRegistrant = NewRegistrant;
	}

	auto DObject::DeferredRegister(DClass* InDClassStaticClass, const char* InPackageName, const char* InName) -> void
	{
		check(!OuterPrivate);
		check(InDClassStaticClass);
		check(!ClassPrivate && "Class is already set for this class, which is unexpected in DeferredRegister");

		ClassPrivate = InDClassStaticClass;
		NamePrivate = FName(InName);
		AddObject();
		if (InPackageName && InPackageName[0] != '\0')
		{
			constexpr std::string_view CppPrefix = "/Cpp/";
			const std::string_view PackageName(InPackageName);
			check(PackageName.starts_with(CppPrefix));
			SetOuterPrivate(FindOrCreateCppPackage(FName(PackageName.substr(CppPrefix.size()))));
		}
	}

	auto DObject::AddObject(std::optional<uint32> ReusedSlot, EObjectInternalFlags InitialFlags) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		GDObjectArray.Add(this, ReusedSlot);
		if (InitialFlags != EObjectInternalFlags::None) SetInternalFlags(InitialFlags);
		if (auto* Package = Cast<DPackage>(OuterPrivate); Package && Package->IsAssetPackage()
			&& !IsTemplateObject()
			&& !EnumHasAnyFlags(ObjectFlags, EObjectFlags::Transient))
		{
			requiref(Package->RegisterTopLevelAsset(this),
				"Top-level asset name '{}' collides in package '{}'.",
				GetName(), Package->GetPackagePath());
		}
	}

	auto DObject::SetOuterPrivate(DObject* NewOuter) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (!NewOuter || OuterPrivate == NewOuter) return;
		if (IsTemplateObject() && GDObjectArray.Contains(this) && !IsGarbage()) return;

		// Outer is structural hierarchy, so accepting a descendant would make every
		// outer-chain query and ownership-tree traversal non-terminating.
		for (const DObject* Current = NewOuter; Current; Current = Current->GetOuter())
		{
			check(Current != this);
		}

		if (GDObjectArray.Contains(this))
		{
			if (!GDObjectArray.IsObjectNameAvailable(NewOuter, NamePrivate, this)) return;
			(void)LowLevelRename(NamePrivate, NewOuter);
			return;
		}
		OuterPrivate = NewOuter;
		Durin::Private::InvalidateSoftObjectCaches();
	}

	auto DObject::GetOutermost() const -> DObject*
	{
		const DObject* Current = this;
		while (Current->GetOuter()) Current = Current->GetOuter();
		return const_cast<DObject*>(Current);
	}

	auto DObject::GetPackage() const -> DPackage*
	{
		return Cast<DPackage>(GetOutermost());
	}

	auto DObject::GetObjectPath() const -> std::string
	{
		const DPackage* Package = GetPackage();
		if (!Package) return GetName();
		const auto& Path = Package->GetPackagePath();
		if (this == Package) return Path.empty() ? Package->GetName() : Path;
		if (Package->IsCppPackage()) return Path + "." + GetName();

		const DObject* TopLevel = this;
		while (TopLevel->GetOuter() && TopLevel->GetOuter() != Package)
			TopLevel = TopLevel->GetOuter();
		if (TopLevel->GetOuter() != Package) return GetName();
		std::string Result = std::format("{}.{}", Path.empty() ? Package->GetName() : Path, TopLevel->GetName());
		if (this == TopLevel) return Result;

		std::vector<std::string> Segments;
		for (const DObject* Current = this; Current && Current != TopLevel; Current = Current->GetOuter())
		{
			Segments.push_back(Current->GetName());
		}
		std::ranges::reverse(Segments);
		Result += ":";
		for (size_t Index = 0; Index < Segments.size(); ++Index)
		{
			if (Index > 0) Result += ".";
			Result += Segments[Index];
		}
		return Result;
	}

	auto DObject::Serialize(FArchive& Ar) -> void
	{
		SerializeDObjectProperties(Ar, *this);
	}

	auto DObject::SerializeCooked(FArchive& Ar) -> void
	{
		Serialize(Ar);
	}

	auto DObject::PostInitProperties() -> void {}

	auto DObject::PostLoad() -> void
	{
	}

	auto RejectPropertyEdit(const DObject& Object, const FPropertyEditProposal& Proposal,
		EPropertyEditRejection Reason, std::shared_ptr<const IObjectValidationCause> Cause) -> std::expected<void, FObjectValidationError>
	{
		return std::unexpected(FObjectValidationError{.Code = EObjectValidationError::PropertyRejected, .ObjectPath = Object.GetObjectPath(),
			.PropertyReason = Reason,
			.PropertyName = Proposal.MemberProperty ? Proposal.MemberProperty->NamePrivate.ToString() : std::string{},
			.Cause = std::move(Cause)});
	}

	auto ToString(const FObjectValidationError& Error) -> std::string
	{
		if (Error.Code == EObjectValidationError::None) return {};
		if (!Error.Message.empty()) return Error.Message;
		if (Error.Code == EObjectValidationError::StructRejected)
			return Error.Cause ? "PostDeserializeRejected: " + Error.Cause->Format()
				: std::format("PostDeserializeRejected: '{}' rejected the loaded value.", Error.StructName);
		if (Error.Cause) return Error.Cause->Format();
		if (Error.Code == EObjectValidationError::PropertyRejected)
		{
			switch (Error.PropertyReason)
			{
			case EPropertyEditRejection::InvalidMetadata: return "The reflected property metadata is unavailable.";
			case EPropertyEditRejection::IncompatibleObject: return "Selected object has an incompatible type.";
			case EPropertyEditRejection::NonFiniteValue: return "The proposed property value must be finite.";
			case EPropertyEditRejection::DegenerateDirection: return "The proposed direction must be nonzero.";
			case EPropertyEditRejection::ParentCycle: return "A material instance cannot create a parent cycle.";
			case EPropertyEditRejection::ReentrantEdit: return "Reentrant property mutation is unsupported.";
			case EPropertyEditRejection::IncompleteDraft: return "Property edits require a complete detached draft.";
			default: return "The object rejected the reflected property proposal.";
			}
		}
		if (Error.Code == EObjectValidationError::InvalidOwnedGraph) return "Owned graph child does not match its owner.";
		return "Object graph validation failed.";
	}

	auto DObject::ValidateLoadedObjectGraph(const FObjectGraphLoadContext&) const -> std::expected<void, FObjectValidationError>
	{
		return {};
	}

	auto DObject::GetLoadedCustomVersion(const FGuid& Key) const -> std::optional<int32>
	{
		const auto It = std::ranges::find(LoadedCustomVersions, Key,
			[](const auto& Entry) { return Entry.first; });
		return It == LoadedCustomVersions.end() ? std::nullopt : std::optional<int32>(It->second);
	}

	auto DObject::WasDeprecatedPropertyLoaded(FName PropertyName) const -> bool
	{
		return std::ranges::contains(LoadedDeprecatedProperties, PropertyName);
	}

	auto DObject::SetLoadedCustomVersions(std::span<const std::pair<FGuid, int32>> Versions) -> void
	{
		LoadedCustomVersions.assign(Versions.begin(), Versions.end());
	}

	auto DObject::ClearLoadedCustomVersions() -> void
	{
		LoadedCustomVersions.clear();
	}

	auto DObject::SetLoadedDeprecatedProperties(std::span<const FName> Properties) -> void
	{
		LoadedDeprecatedProperties.assign(Properties.begin(), Properties.end());
	}

	auto DObject::ClearLoadedDeprecatedProperties() -> void
	{
		LoadedDeprecatedProperties.clear();
	}

	auto DObject::PreEditChangeProperty(FPropertyEditProposal& Proposal) -> std::expected<void, FObjectValidationError>
	{
		(void)Proposal;
		return {};
	}

	auto DObject::PostEditChange() -> void
	{
		CheckGameThread();
		PostEditChangeProperty({});
	}

	auto DObject::PreEditUndo() -> void
	{
	}

	auto DObject::PostEditUndo() -> void
	{
		if (IsValid(this)) PostEditChange();
	}
	auto DObject::PostEditUndo(std::shared_ptr<ITransactionObjectAnnotation>) -> void
	{
		DObject::PostEditUndo();
	}
	auto DObject::FindOrCreateTransactionAnnotation() const -> std::shared_ptr<ITransactionObjectAnnotation>
	{
		return {};
	}
	auto OnObjectTransacted() -> TMulticastDelegate<void(DObject&, const FTransactionObjectEvent&)>&
	{
		static TMulticastDelegate<void(DObject&, const FTransactionObjectEvent&)> Event;
		return Event;
	}

	namespace
	{
		uint64 PropertyEditStateEpoch = 1;
	}

	auto GetPropertyEditStateEpoch() -> uint64 { return PropertyEditStateEpoch; }
	auto InvalidatePropertyEditState() -> void { ++PropertyEditStateEpoch; }

	auto DObject::PostTransacted(const FTransactionObjectEvent& Event) -> void
	{
		if (Event.Type == ETransactionObjectEventType::UndoRedo) InvalidatePropertyEditState();
		OnObjectTransacted().Broadcast(*this, Event);
	}

	auto DObject::CanEditChange(const FProperty* Property) const -> bool
	{
		return Property && !Property->HasAnyPropertyFlags(EPropertyFlags::ReadOnly);
	}

	auto OnObjectPropertyChanged() -> TMulticastDelegate<void(DObject&, const FPropertyChangedEvent&)>&
	{
		static TMulticastDelegate<void(DObject&, const FPropertyChangedEvent&)> Event;
		return Event;
	}

	auto DObject::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		NotifyObjectPropertyChanged(*this, Event);
	}

	auto NotifyObjectPropertyChanged(DObject& Object, const FPropertyChangedEvent& Event) -> void
	{
		// Editability may depend on a different owner, for example a volume's box.
		InvalidatePropertyEditState();
		OnObjectPropertyChanged().Broadcast(Object, Event);
	}

	auto DObject::Modify(bool bAlwaysMarkDirty) -> bool
	{
		CheckGameThread();
		auto* Recording = GUndo;
		const bool bCanRecord = Recording && HasAnyObjectFlags(EObjectFlags::Transactional) && CanTransactObject(*this);
		if (bAlwaysMarkDirty) MarkPackageDirty();
		if (!bCanRecord || GUndo != Recording || !IsValid(this) || !Recording->CanSaveObject()) return false;
		Recording->SaveObject(this);
		return true;
	}

	auto DObject::MarkPackageDirty() -> void
	{
		if (IsTemplateObject() || GIsTransacting) return;
		auto* Outermost = this;
		while (!Outermost->HasAnyObjectFlags(EObjectFlags::Transient))
		{
			if (auto* Outer = Outermost->GetOuter()) Outermost = Outer;
			else
			{
				if (auto* Package = Cast<DPackage>(Outermost)) Package->MarkDirty();
				return;
			}
		}
	}

	auto DObject::AddReferencedObjects(FReferenceCollector& Collector) -> void
	{
		Private::FGCReferenceSchemaRegistry::Visit(*this, Collector);
	}

	auto DObject::BeginDestroy() -> void
	{
		ClearAllCachedCookedPlatformData();
	}

	auto DObject::IsReadyForFinishDestroy() -> bool
	{
		return true;
	}

	auto DObject::FinishDestroy() -> void
	{
	}

	auto DObject::IsA(const DClass* InClass) const -> bool
	{
		if (!InClass)
		{
			return false;
		}

		for (const DClass* Class = GetClass(); Class; Class = Class->GetSuperClass())
		{
			if (Class == InClass)
			{
				return true;
			}
		}
		return false;
	}

	auto Z_Construct_DClass_DObject_NoRegister() -> DClass*
	{
		return DObject::GetPrivateStaticClass();
	}

	static auto DequeuePendingAutoRegistrants(std::vector<FPendingRegistrant>& OutPendingRegistrants) -> void
	{
		FPendingRegistrant* Current = GFirstPendingRegistrant;
		GFirstPendingRegistrant = nullptr;
		GLastPendingRegistrant = nullptr;

		while (Current)
		{
			OutPendingRegistrants.push_back(*Current);
			FPendingRegistrant* Next = Current->NextAutoRegister;
			delete Current;
			Current = Next;
		}
	}

	auto DObjectProcessRegistrants() -> void
	{
		std::vector<FPendingRegistrant> PendingRegistrants;
		DequeuePendingAutoRegistrants(PendingRegistrants);
		for (size_t i = 0; i < PendingRegistrants.size(); ++i)
		{
			const FPendingRegistrant& Registrant = PendingRegistrants[i];

			// May enqueue more pending registrants, so process one at a time
			DObjectForceRegistration(Registrant.Object);

			// Should have been set by DeferredRegister()
			check(Registrant.Object->GetClass());

			// Register may have resulted in new pending registrants being enqueued, so dequeue those.
			DequeuePendingAutoRegistrants(PendingRegistrants);
		}
	}

	auto DObjectForceRegistration(DObject* Object) -> void
	{
		std::unordered_map<DObject*, FPendingRegistrantInfo>& PendingRegistrants = FPendingRegistrantInfo::GetMap();
		// See if this object is pending registration
		auto It = PendingRegistrants.find(Object);
		if (It != PendingRegistrants.end())
		{
			const FPendingRegistrantInfo& Info = It->second;

			DClass* StaticClass = Info.StaticClassFn();
			const char* PackageName = Info.PackageName.c_str();
			const char* Name = Info.Name.c_str();
			Object->DeferredRegister(StaticClass, PackageName, Name);

			// Remove from pending registrants
			PendingRegistrants.erase(It);
		}
	}

	auto RegisterCompiledInInfo(FClassRegisterFunc InOuterRegister, FClassRegisterFunc InInnerRegister, const char* InName, FClassRegistrationInfo& InInfo) -> void
	{
		check(InOuterRegister);
		check(InInnerRegister);
		FClassDeferredRegistry::Get().AddRegistration(InOuterRegister, InInnerRegister, InName, InInfo);
	}

	auto RegisterCompiledInInfo(const FClassRegisterCompiledInInfo* ClassInfo, size_t NumClassInfo) -> void
	{
		for (size_t Index = 0; Index < NumClassInfo; ++Index)
		{
			const FClassRegisterCompiledInInfo& Info = ClassInfo[Index];
			RegisterCompiledInInfo(Info.OuterRegister, Info.InnerRegister, Info.Name, *Info.Info);
		}
	}

	auto RegisterCompiledInInfo(FEnumRegisterFunc InOuterRegister, FEnumRegisterFunc InInnerRegister, const char* InName, FEnumRegistrationInfo& InInfo) -> void
	{
		check(InOuterRegister);
		check(InInnerRegister);
		FEnumDeferredRegistry::Get().AddRegistration(InOuterRegister, InInnerRegister, InName, InInfo);
	}

	auto RegisterCompiledInInfo(const FEnumRegisterCompiledInInfo* EnumInfo, size_t NumEnumInfo) -> void
	{
		for (size_t Index = 0; Index < NumEnumInfo; ++Index)
		{
			const FEnumRegisterCompiledInInfo& Info = EnumInfo[Index];
			RegisterCompiledInInfo(Info.OuterRegister, Info.InnerRegister, Info.Name, *Info.Info);
		}
	}

	static auto RegisterAllCompiledInClasses() -> void
	{
		std::vector<FClassDeferredRegistry::FRegistrant>& Registrations = FClassDeferredRegistry::Get().GetRegistrations();
		for (FClassDeferredRegistry::FRegistrant& Registrant : Registrations)
		{
			if (!Registrant.Info->InnerSingleton)
			{
				Registrant.Info->InnerSingleton = Registrant.InnerRegister();
			}
		}
	}

	static auto RegisterAllCompiledInEnums() -> void
	{
		std::vector<FEnumDeferredRegistry::FRegistrant>& Registrations = FEnumDeferredRegistry::Get().GetRegistrations();
		for (FEnumDeferredRegistry::FRegistrant& Registrant : Registrations)
		{
			if (!Registrant.Info->InnerSingleton)
			{
				Registrant.Info->InnerSingleton = Registrant.InnerRegister();
			}
		}
	}

	static auto LoadAllCompiledInDefaultProperties() -> void
	{
		std::vector<FClassDeferredRegistry::FRegistrant>& Registrations = FClassDeferredRegistry::Get().GetRegistrations();
		for (FClassDeferredRegistry::FRegistrant& Registrant : Registrations)
		{
			if (!Registrant.Info->OuterSingleton)
			{
				Registrant.Info->OuterSingleton = Registrant.OuterRegister();
			}
		}
	}

	static auto LoadAllCompiledInEnumValues() -> void
	{
		std::vector<FEnumDeferredRegistry::FRegistrant>& Registrations = FEnumDeferredRegistry::Get().GetRegistrations();
		for (FEnumDeferredRegistry::FRegistrant& Registrant : Registrations)
		{
			if (!Registrant.Info->OuterSingleton)
			{
				Registrant.Info->OuterSingleton = Registrant.OuterRegister();
			}
		}
	}

	static auto SortDefaultObjectClasses(std::vector<DClass*>& Classes) -> void
	{
		auto ClassDepth = [](const DClass* Class) {
			uint32 Depth = 0;
			for (; Class; Class = Class->GetSuperClass()) ++Depth;
			return Depth;
		};
		std::ranges::sort(Classes, [&](const DClass* Left, const DClass* Right) {
			const uint32 LeftDepth = ClassDepth(Left);
			const uint32 RightDepth = ClassDepth(Right);
			if (LeftDepth != RightDepth) return LeftDepth < RightDepth;
			return Left->GetQualifiedName().ToString() < Right->GetQualifiedName().ToString();
		});
	}

	auto Private::ReleaseClassDefaultObjectsForBatch(std::vector<DClass*> Classes) -> bool
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		SortDefaultObjectClasses(Classes);
		bool bReleased = false;
		for (DClass* Class : Classes | std::views::reverse)
		{
			if (DObject* Object = Class->ReleaseDefaultObjectOwnership())
			{
				MarkTemplateObjectHierarchyAsGarbage(Object);
				bReleased = true;
			}
		}
		return bReleased;
	}

	auto Private::CreateClassDefaultObjectsForBatch(std::span<DClass* const> Classes) -> bool
	{
		std::vector<DClass*> BatchClasses;
		std::unordered_set<DClass*> AddedClasses;
		for (DClass* Class : Classes)
		{
			for (DClass* CurrentClass = Class; CurrentClass != nullptr; CurrentClass = CurrentClass->GetSuperClass())
			{
				if (AddedClasses.insert(CurrentClass).second)
				{
					BatchClasses.push_back(CurrentClass);
				}
			}
		}
		SortDefaultObjectClasses(BatchClasses);

		std::vector<DClass*> EligibleClasses;
		for (DClass* Class : BatchClasses)
		{
			if (Class->ResolveDefaultObjectEligibility()) EligibleClasses.push_back(Class);
		}

		std::vector<DClass*> ConstructedClasses;
		auto FailBatch = [&](DClass* FailedClass, EClassDefaultObjectReason Reason) {
			DURIN_ERROR(STR("Class-default batch failed at '{}' with reason {}."),
				FailedClass ? FailedClass->GetQualifiedName().ToString() : std::string("<null>"),
				static_cast<uint32>(Reason));
			for (auto It = ConstructedClasses.rbegin(); It != ConstructedClasses.rend(); ++It)
			{
				DClass* Class = *It;
				DObject* Object = Class->FailDefaultObjectConstruction(
					Class == FailedClass ? Reason : EClassDefaultObjectReason::ConstructionFailed);
				Private::MarkTemplateObjectHierarchyAsGarbage(Object);
			}
			for (DClass* Class : EligibleClasses)
			{
				if (Class->GetDefaultObjectState() == EClassDefaultObjectState::Uninitialized)
				{
					Class->FailDefaultObjectConstruction(
						Class == FailedClass ? Reason : EClassDefaultObjectReason::ConstructionFailed);
				}
			}
			RequestGarbageCollection();
		};

		for (DClass* Class : EligibleClasses)
		{
			if (const DClass* SuperClass = Class->GetSuperClass())
			{
				const EClassDefaultObjectState SuperState = SuperClass->GetDefaultObjectState();
				const bool bConstructedInThisBatch = std::ranges::contains(ConstructedClasses, SuperClass);
				if (SuperState == EClassDefaultObjectState::Uninitialized
					|| (SuperState == EClassDefaultObjectState::Constructing && !bConstructedInThisBatch)
					|| SuperState == EClassDefaultObjectState::Failed)
				{
					FailBatch(Class, EClassDefaultObjectReason::MissingSuperclassDisposition);
					return false;
				}
			}
			if (!Class->BeginDefaultObjectConstruction())
			{
				FailBatch(Class, EClassDefaultObjectReason::ConstructionFailed);
				return false;
			}

			FStaticConstructObjectParameters Params;
			Params.Class = Class;
			Params.Outer = Class;
			const std::string& ShortName = Class->GetShortName();
			Params.Name = FName(std::format(
				"Default__{}", ShortName.empty() ? Class->GetQualifiedName().ToString() : ShortName));
			Params.Size = Class->GetStructureSize();
			Params.Purpose = EObjectConstructionPurpose::ClassDefaultObject;
			DObject* Object = StaticConstructObject(Params);
			Class->SetPendingDefaultObject(Object);
			ConstructedClasses.push_back(Class);
			const auto RecursiveIt = std::ranges::find_if(ConstructedClasses, [](const DClass* ConstructedClass) {
				return ConstructedClass->bRecursiveDefaultObjectAccess.load(std::memory_order_relaxed);
			});
			if (RecursiveIt != ConstructedClasses.end())
			{
				FailBatch(*RecursiveIt, EClassDefaultObjectReason::RecursiveConstruction);
				return false;
			}
		}

		for (DClass* Class : ConstructedClasses) Class->PublishDefaultObject();
		return true;
	}

	auto ProcessNewlyLoadedDObjects() -> void
	{
		FClassDeferredRegistry& ClassRegistry = FClassDeferredRegistry::Get();
		FEnumDeferredRegistry& EnumRegistry = FEnumDeferredRegistry::Get();

		std::vector<DStruct*> BatchStructs;
		{
			FTypeRegistrationBatch Batch;
			RegisterAllCompiledInClasses();
			RegisterAllCompiledInEnums();
			LoadAllCompiledInDefaultProperties();
			LoadAllCompiledInEnumValues();
			ProcessRegisteredCppPackages();
			AttachCoreIntrinsicTypesToCppPackage();
			GetTransientPackage();

			for (DStruct* Struct : Batch.Structs) require(Struct->Link());
			for (DClass* Class : Batch.Classes) require(Class->Link());
			BatchStructs = std::move(Batch.Structs);
		}

		std::vector<DClass*> BatchClasses;
		const std::array IntrinsicClasses{
			DObject::StaticClass(),
			DType::StaticClass(),
			DStructBase::StaticClass(),
			DClass::StaticClass(),
			DStruct::StaticClass(),
			DEnum::StaticClass()};
		BatchClasses.insert(BatchClasses.end(), IntrinsicClasses.begin(), IntrinsicClasses.end());
		for (const FClassDeferredRegistry::FRegistrant& Registrant : ClassRegistry.GetRegistrations())
		{
			if (Registrant.Info->OuterSingleton) BatchClasses.push_back(Registrant.Info->OuterSingleton);
		}
		for (DClass* Class : BatchClasses)
		{
			require(Class->Link());
			const auto Error = Class->LinkFunctions();
			requiref(Error == EFunctionLinkError::None, "Failed to link functions for '{}': {}",
				Class->GetQualifiedName().ToString(), ToString(Class->GetFunctionLinkDiagnostic()));
		}
		(void)Private::CreateDStructDefaultsForBatch(BatchStructs);
		(void)Private::CreateClassDefaultObjectsForBatch(BatchClasses);

		ClassRegistry.ClearRegistrations();
		EnumRegistry.ClearRegistrations();
	}
}

COREDOBJECT_API Durin::DClass* Durin::Z_Construct_DClass_DObject()
{
	if (!Durin::Z_Registration_Info_DClass_DObject.OuterSingleton)
	{
		Durin::Z_Registration_Info_DClass_DObject.OuterSingleton = Durin::Z_Construct_DClass_DObject_Statics::Construct();
	}
	check(Durin::Z_Registration_Info_DClass_DObject.OuterSingleton->GetClass());
	return Durin::Z_Registration_Info_DClass_DObject.OuterSingleton;
}
