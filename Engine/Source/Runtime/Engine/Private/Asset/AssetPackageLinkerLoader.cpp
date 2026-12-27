#include "AssetLoadAuditInternal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "AssetPackageLinker.h"
#include "ValidatedLoosePackage.h"
#include "AssetPackageTaggedCodec.h"
#include "AssetPackageLinkerSchema.h"
#include "Engine/World.h"
#include "DObject/OverridableManager.h"
#include "AssetLiveLoadGuard.h"
#include "AssetObjectLoadTiming.h"

#include "AssetPackageArchive.h"
#include "Asset/Load.h"
#include "Misc/MountPaths.h"
#include "AssetRuntimeStateInternal.h"
#include "AssetRegistry/Publication.h"

#include "DObject/Class.h"
#include "DObject/Archive.h"
#include "DObject/DObjectArray.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/Object.h"
#include "DObject/Package.h"
#include "DObject/PackageCapture.h"
#include "DObject/StrongObjectPtr.h"
#include "Threading/RunnableThread.h"
#include "Tasks/Task.h"
#include "Tasks/TaskScheduler.h"
#include "Profiling/Profiling.h"

namespace Durin::AssetPrivate
{
	using LinkerSchema::EPropertyLoadRoute;

	namespace
	{
		auto LinkerApplyError(UnifiedError::FError Error, std::string_view Path = {})
			-> std::unexpected<UnifiedError::FError>
		{
			if (!Path.empty()) Error.PushContext("object", std::string(Path));
			return std::unexpected(std::move(Error));
		}

		auto FindExistingInner(DObject* Outer, std::string_view Name, EObjectQueryScope Scope) -> DObject*
		{
			// Serialized exports match the exact display spelling, not just FName identity.
			for (auto* Object : GDObjectArray.GetObjectsWithOuter(Outer, Scope))
				if (Object->GetName() == Name) return Object;
			return nullptr;
		}

		struct FExportView
		{
			const ObjectPackage::FPackageExport* Export = nullptr;
			DClass* Class = nullptr;
			std::string Path;
			uint64 OuterId = 0;
			bool bNeedsLoad = true;
		};

		auto BuildExportViews(FPackageLoadContext& Load, const ObjectPackage::FLinkerTables& Linker,
			std::vector<FExportView>& Out) -> void
		{
			std::vector<FExportView> Views;
			Views.reserve(Linker.Exports.size());
			for (size_t Index = 0; Index < Linker.Exports.size(); ++Index)
			{
				ObjectPackage::FPackageIndex PackageIndex;
				std::string Path;
				if (!ObjectPackage::FPackageIndex::TryExport(Index, PackageIndex)
					|| !Linker.TryResolvePath(PackageIndex, Path))
					return Load.Fail(UnifiedError::FError{Durin::AssetLoadErrors::InvalidObjectGraph, "An export path cannot be resolved."});
				const auto& Export = Linker.Exports[Index];
				uint64 OuterId = 0;
				if (!Export.Outer.IsNull())
				{
					if (!Export.Outer.IsExport() || Export.Outer.GetTableIndex() >= Index)
						return Load.Fail(UnifiedError::FError{Durin::AssetLoadErrors::InvalidObjectGraph, "Export Outer topology is not constructible in table order."}, Path);
					OuterId = static_cast<uint64>(Export.Outer.GetTableIndex() + 1);
				}
				Views.push_back({&Export, nullptr, std::move(Path), OuterId});
			}
			Out = std::move(Views);
			return;
		}
		// Runtime decisions use counts. Detailed records exist only under an audit scope.
		struct FLinkerCompatibilityEvidence
		{
			uint64 CanonicalizedIdentityCount = 0;
			uint64 DeprecatedFieldRouteCount = 0;
			uint64 DiscardedFieldCount = 0;
			std::optional<FAssetLoadAudit> Details;
			FLinkerCompatibilityEvidence()
			{
				if (GetActiveAssetLoadAudit()) Details.emplace();
			}
			auto RecordDeprecated(const FPackagePath& Package, const std::string& ObjectPath,
				const ObjectPackage::FPropertyTag& Tag, FName Property) -> void
			{
				++DeprecatedFieldRouteCount;
				if (Details) Details->DeprecatedRouteEvidence.push_back({
					.PackagePath = Package, .ObjectPath = ObjectPath,
					.DeclaringType = Tag.DeclaringType, .StoredFieldName = Tag.FieldName,
					.DeprecatedPropertyName = Property.ToString()});
			}

			auto TransferAudit() -> void
			{
				if (auto* Audit = GetActiveAssetLoadAudit(); Audit && Details)
				{
					Audit->CanonicalizationEvidence.insert(Audit->CanonicalizationEvidence.end(),
						std::make_move_iterator(Details->CanonicalizationEvidence.begin()),
						std::make_move_iterator(Details->CanonicalizationEvidence.end()));
					Audit->DeprecatedRouteEvidence.insert(Audit->DeprecatedRouteEvidence.end(),
						std::make_move_iterator(Details->DeprecatedRouteEvidence.begin()),
						std::make_move_iterator(Details->DeprecatedRouteEvidence.end()));
				}
			}
		};

		auto LexToString(ELoadingOperation Operation) -> std::string_view
		{
			switch (Operation)
			{
			case ELoadingOperation::Construct: return "create";
			case ELoadingOperation::Restore: return "preload";
			case ELoadingOperation::Validate: return "validate";
			case ELoadingOperation::PostLoad: return "postload";
			}
			return "unknown";
		}

		FExportTestHooks ExportHooks;
		constexpr size_t ExportsPerSlice = 32;

		// The owner keeps the loader, bindings, archive and pin alive until Done.
		// No object pointer or archive is released by a worker task.
		struct FExportWork
		{
			std::unique_ptr<FLoadingObjectEvent> Access;
			std::shared_ptr<FPackageExportRead> Read;
			FThreadEvent Done;
			std::exception_ptr Exception;
			bool bRan = false;
			bool bRejected = false;
			bool bSubmitted = false;

			auto Join() -> void { if (bSubmitted) Done.Wait(); }

			template<ELoadingOperation Operation>
			auto Launch(FExportLanes& Lanes, const FPackagePath& Path, size_t Index, DClass* Type, auto Body) -> void
			{
				(void)Tasks::Launch("Asset.Export", [this, Body, Path, Index, Type,
					Id = Lanes.ExecutionId, Signal = Lanes.Progress, Observer = ExportHooks.ObserveWorker] {
					try
					{
						DURIN_PROFILE_CPU_ZONE_NAMED("Asset.WorkerExport");
						DURIN_PROFILE_CPU_ZONE_TEXT(std::format("execution={} export={} op={} type={} {}", Id, Index,
							LexToString(Operation), Type->GetQualifiedName().ToString(), Path.GetView()));
						FAssetLiveLoadGuard Guard(true, true);
						if constexpr (Operation != ELoadingOperation::Construct)
						{
							bRan = Access->TryRunOnTarget([&](DObject&) {
								if (Observer) Observer(Path, Type, Operation, true);
								Body();
								if (Observer) Observer(Path, Type, Operation, false);
							});
						}
						else
						{
							if (Observer) Observer(Path, Type, Operation, true);
							bRan = Body();
							if (Observer) Observer(Path, Type, Operation, false);
						}
						bRejected = Guard.WasRejected();
					}
					catch (...) { Exception = std::current_exception(); }
					Done.Trigger();
					Signal->Trigger();
				}, Lanes.Priority > 0 ? Tasks::ETaskPriority::High : Tasks::ETaskPriority::Normal);
				bSubmitted = true;
			}

			auto Consume(FPackageLoadContext& Load) -> bool
			{
				require(Done.IsTriggered());
				if (Exception) std::rethrow_exception(Exception);
				if (bRejected) Load.Fail(FAssetLiveLoadGuard::RejectionError());
				return bRan;
			}
		};

		class FPackageLinkerLoader;
		struct FObjectLoadBinding
		{
			FPackageLinkerLoader* Loader;
			size_t ExportIndex;
		};
		// Like UE's linker annotation: one temporary object -> loader/index relation.
		// Owner-thread only; loaders detach before rollback or candidate destruction.
		std::unordered_map<DObject*, FObjectLoadBinding> ObjectLoadBindings;

		// Owns decoded-package data and loading behavior. Publication and PostLoad
		// remain with the enclosing ordinary operation or private batch.
		class FPackageLinkerLoader
		{
		public:
			FPackageLinkerLoader() = default;
			FPackageLinkerLoader(const FPackageLinkerLoader&) = delete;
			auto operator=(const FPackageLinkerLoader&) -> FPackageLinkerLoader& = delete;
			~FPackageLinkerLoader() { if (Work) Work->Join(); DetachExports(); }

			auto InspectValue(ObjectPackage::FPropertyTypeName Type, const ObjectPackage::FSerializedValue& Value,
				const std::string* EvidencePath) -> void;
			auto InitializePreload(const FLinkerLoadOptions& Options, FPackageLoadBindings InBindings) -> void;
			auto DetachExports() -> void;
			auto Preload(DObject* Object) -> void { PreloadPackageObject(Load, Object); }
			auto PreloadExport(size_t Index, FExportLanes* Lanes = nullptr) -> void;
			auto Issue(FExportLanes* Lanes, ELoadingOperation Operation, DClass* Type, DObject* Target) -> bool
			{
				if (!Lanes || ExportHooks.bOwnerOnly || !IsTaskSchedulerRunning()) return false;
				auto Access = Lanes->Batch.TryIssue(Operation, Type, Target);
				if (!Access) return false;
				Work = std::make_unique<FExportWork>();
				Work->Access = std::move(Access);
				return true;
			}
			auto RestoreOverrides(size_t ObjectIndex, std::unique_ptr<FOverriddenPropertyRestoreContext> Restoration) -> void;

			ObjectPackage::FLinkerTables Linker;
			FPackageLoadContext Load;
			std::vector<FExportView> Exports;
			std::vector<FPackagePath> LiveDependencies;
			std::vector<DObject*> Objects;
			const std::unordered_set<DObject*>* ExistingObjects = nullptr;
			auto IsExisting(DObject* Object) const -> bool
			{
				return ExistingObjects && ExistingObjects->contains(Object);
			}
			DPackage* Package = nullptr;
			FLinkerCompatibilityEvidence Compatibility;
			FPackageLoadBindings Bindings;
			FArchiveState Context;
			std::function<bool()> IsCancelled;
			size_t CreateIndex = 0;
			size_t PreloadIndex = 0;
			bool bYielded = false;
			std::unordered_set<DObject*> Pinned;
			std::unique_ptr<FExportWork> Work;
		};

		// Authored dependencies must be admitted before construction. Migration evidence
		// follows the same walk, stopping at a deprecated field or a Map key.
		auto FPackageLinkerLoader::InspectValue(ObjectPackage::FPropertyTypeName Type,
			const ObjectPackage::FSerializedValue& Value, const std::string* EvidencePath) -> void
		{
			using K = ObjectPackage::EValueKind;
			switch (Type.GetKind())
			{
			case K::Struct:
				if (!Context.bCooking && !FindStructByQualifiedName(FName(Type.GetQualifiedName())))
					return Load.Fail(UnifiedError::FError{AssetLoadErrors::UnsupportedProperty, "Serialized struct is unavailable or has an invalid schema."});
				for (const auto& Tag : Value.Properties)
				{
					const auto Binding = Load.Schema.Resolve(Tag);
					if (Binding.Route == EPropertyLoadRoute::Removed)
					{
						if (!Context.bCooking) ++Load.DiscardedFieldCount;
						continue;
					}
					if (!Context.bCooking && Binding.Route == EPropertyLoadRoute::Incompatible)
						return Load.Fail(UnifiedError::FError{AssetLoadErrors::UnsupportedProperty,
							std::format("Serialized struct field {}::{} is incompatible with the live schema.", Tag.DeclaringType, Tag.FieldName)});
					const bool bDeprecated = Binding.Route == EPropertyLoadRoute::Deprecated;
					if (bDeprecated && EvidencePath)
						Compatibility.RecordDeprecated(Linker.Metadata.PackagePath, *EvidencePath, Tag, Binding.Property->NamePrivate);
					if (!Context.bCooking || !bDeprecated)
						InspectValue(Tag.Type, Tag.Value, bDeprecated ? nullptr : EvidencePath);
					if (Load.IsError()) return;
				}
				break;
			case K::Array:
			case K::FixedArray:
			case K::Map:
			{
				const auto Parameters = Type.GetParameters();
				const size_t Arity = Parameters.size();
				for (size_t Side = 0; Side < Arity; ++Side)
				{
					const auto Child = Parameters[Side];
					const auto Kind = Child.GetKind();
					const auto* Path = Arity == 2 && Side == 0 ? nullptr : EvidencePath;
					if (Context.bCooking && !Path) continue;
					if (Kind != K::Struct && Kind != K::Array && Kind != K::FixedArray && Kind != K::Map
						&& (Context.bCooking || Kind != K::HardReference)) continue;
					for (size_t Index = Side; Index < Value.Elements.size(); Index += Arity)
					{
						InspectValue(Child, Value.Elements[Index], Path);
						if (Load.IsError()) return;
					}
				}
				break;
			}
			case K::HardReference:
				if (!Context.bCooking && Value.Reference.IsImport())
				{
					const ObjectPackage::FPackageImport* Import = nullptr;
					if (!Linker.TryGetImport(Value.Reference, Import) || !Import)
						return Load.Fail(UnifiedError::FError{PackageReadErrors::CorruptFile, "Hard-reference import is invalid."});
					LiveDependencies.push_back(Import->ObjectPath.GetPackagePath());
				}
				break;
			default: break;
			}
		}

		auto ValidateLinker(FPackageLinkerLoader& Application, const FLinkerLoadOptions& Options) -> void
		{
			auto& Load = Application.Load;
			if (Load.IsError()) return;
			FScopedObjectLoadPhase Phase(Application.Linker.Metadata.PackagePath, EObjectLoadPhase::ValidateSchema);
			auto& Linker = Application.Linker;
			std::string VersionError;
			if (!FCustomVersionRegistry::Validate(Linker.Metadata.CustomVersions, VersionError))
			{
				return Load.Fail(UnifiedError::FError{Durin::PackageReadErrors::UnsupportedVersion, VersionError});
			}
			if (auto Result = Load.Schema.FixupSerializedNames(
				Linker, Application.Compatibility.CanonicalizedIdentityCount,
				Application.Compatibility.Details ? &Application.Compatibility.Details->CanonicalizationEvidence : nullptr); !Result)
			{
				return Load.Fail(std::move(Result.error()));
			}
            for (const auto* Dependencies : {&Linker.Metadata.HardPackageDependencies,
                &Linker.Metadata.SoftPackageDependencies, &Linker.Metadata.BuildPackageDependencies})
                for (const auto& Dependency : *Dependencies)
                    if (Dependency.GetView().starts_with("/Plugins/")
                        && !FMountPaths::FindMountForVirtualPath(Dependency.GetView()))
                    {
                        return Load.Fail(UnifiedError::FError{Durin::AssetLoadErrors::MissingDependency, "Serialized plugin reference '" + Dependency.ToString()
                            + "' has no active mount. Enable the required plugin and restart before editing or saving this package."});
                    }
			auto& Exports = Application.Exports;
			BuildExportViews(Load, Linker, Exports);
			if (Load.IsError()) return;
			if (FObjectLoadTimingSession::IsActive())
			{
				uint64 PropertyCount = 0;
				for (const auto& Export : Exports) PropertyCount += Export.Export->Properties.size();
				FObjectLoadTimingSession::RecordPackage(Linker.Metadata.PackagePath, Exports.size(), PropertyCount);
			}
			// A missing domain may otherwise surface as a field type mismatch before Serialize runs.
			std::vector<std::pair<DClass*, FCustomVersionDefinition>> MissingVersions;
			for (const auto& Definition : FCustomVersionRegistry::GetAll())
			{
				if (Definition.RequiredByClasses.empty()
					|| std::ranges::contains(Linker.Metadata.CustomVersions, Definition.Guid, &FCustomVersion::Guid)) continue;
				for (const auto& Name : Definition.RequiredByClasses)
					if (auto* RequiredClass = FindClassByQualifiedName(FName(Name)))
						MissingVersions.emplace_back(RequiredClass, Definition);
			}
			Application.Context.bCooking = Options.bCooked;
			Application.Context.bFilterEditorOnly = Options.bCooked;
			Application.Context.Target = Options.Target;
			auto& LiveDependencies = Application.LiveDependencies;
			bool bHasWorld = false;
			for (FExportView& Object : Exports)
			{
				DClass* Class = Object.Class = Cast<DClass>(Load.Schema.FindOwner(FName(Object.Export->ClassName)));
				if (!Class)
				{
					return Load.Fail(UnifiedError::FError{Durin::AssetLoadErrors::UnknownClass, std::format("Serialized class '{}' is unavailable. Enable its required plugin and restart, or restore its native provider, before editing or saving this package.", Object.Export->ClassName)}, Object.Path);
				}
				if (!Object.OuterId && Class->IsChildOf(DWorld::StaticClass()) && std::exchange(bHasWorld, true))
					return Load.Fail(UnifiedError::FError{PackageReadErrors::CorruptFile, "Multiple top-level Worlds."}, Object.Path);
				if (Class->HasAnyClassFlags(EClassFlags::Abstract))
					return Load.Fail(UnifiedError::FError{AssetLoadErrors::InvalidPackageType,
						std::format("Cannot load export of abstract class '{}'. The package must store a concrete export class.",
							Object.Export->ClassName)}, Object.Path);
				for (const auto& [RequiredClass, Version] : MissingVersions)
					if (Class->IsChildOf(RequiredClass))
						return Load.Fail(UnifiedError::FError{Durin::PackageReadErrors::UnsupportedVersion,
							std::format("{} requires custom version '{}' {} at {}; file version is missing.",
								Object.Export->ClassName, Version.Name, Version.Guid.ToString(), Version.CurrentVersion)}, Object.Path);
				for (const ObjectPackage::FPropertyTag& Property : Object.Export->Properties)
				{
					auto* DeclaringClass = Load.Schema.FindOwner(FName(Property.DeclaringType));
					bool bDeclaringClassMatches = false;
					for (DClass* Ancestor = Class; Ancestor; Ancestor = Ancestor->GetSuperClass())
						if (Ancestor == DeclaringClass)
						{
							bDeclaringClassMatches = true;
							break;
						}
					const auto Binding = Load.Schema.Resolve(Property);
					if (!Options.bCooked && bDeclaringClassMatches && Binding.Route == EPropertyLoadRoute::Removed)
					{
						// A custom serializer can still consume the field during preload.
						continue;
					}
					// Cooked native fields still require exact Archive manifest consumption.
					const bool bCookedNativeCandidate = Options.bCooked
						&& (!bDeclaringClassMatches || !Binding.bHasCurrentProperty);
					const bool bCompatible = (bDeclaringClassMatches && Binding.Route == EPropertyLoadRoute::Current)
						|| Binding.Route == EPropertyLoadRoute::Deprecated || bCookedNativeCandidate;
					if (!bCompatible)
					{
						return Load.Fail(UnifiedError::FError{Durin::AssetLoadErrors::UnsupportedProperty, std::format("Serialized field {}::{} is incompatible with the live schema.",
								Property.DeclaringType, Property.FieldName)}, Object.Path);
					}
					if (!Options.bCooked && Binding.Route == EPropertyLoadRoute::Deprecated)
						Application.Compatibility.RecordDeprecated(Linker.Metadata.PackagePath, Object.Path, Property, Binding.Property->NamePrivate);
					Application.InspectValue(Property.Type, Property.Value, &Object.Path);
					if (Load.IsError()) return;
				}
			}
			if (bHasWorld != EnumHasAnyFlags(Linker.Metadata.Summary.PackageFlags, EPackageFlags::ContainsMap))
				return Load.Fail(UnifiedError::FError{PackageReadErrors::CorruptFile, "World exports disagree with ContainsMap."});
			std::ranges::sort(LiveDependencies);
			LiveDependencies.erase(std::ranges::unique(LiveDependencies).begin(), LiveDependencies.end());
			if (Exports.empty())
			{
				return Load.Fail(UnifiedError::FError{Durin::AssetLoadErrors::InvalidObjectGraph, "Package has no object exports."});
			}
		}

		auto CreateLinkerSkeleton(FPackageLinkerLoader& Application, std::vector<TStrongObjectPtr<DObject>>& Pins,
			FExportLanes* Lanes = nullptr) -> void
		{
			auto& Load = Application.Load;
			if (Load.IsError()) return;
			FScopedObjectLoadPhase Phase(Application.Linker.Metadata.PackagePath, EObjectLoadPhase::CreateExports, Application.Exports.size());
			auto& Exports = Application.Exports;
			auto& Objects = Application.Objects;
			auto* Package = Application.Package;
			const auto Scope = Package->IsGraphPrivate() ? EObjectQueryScope::IncludeUnpublished : EObjectQueryScope::LiveOnly;
			auto& Pinned = Application.Pinned;
			auto& Index = Application.CreateIndex;
			const auto End = Lanes ? std::min(Exports.size(), Index + ExportsPerSlice) : Exports.size();
			Application.bYielded = false;
			for (; Index < End; ++Index)
			{
				if (Application.IsCancelled && Application.IsCancelled())
					return Load.Fail(UnifiedError::FError{AssetLoadErrors::Cancelled, "Package graph preparation cancelled."});
				const FExportView& Descriptor = Exports[Index];
				DClass* Class = Descriptor.Class;
				if (!Class || !Class->ClassConstructor)
				{
					return Load.Fail(UnifiedError::FError{Durin::AssetLoadErrors::UnknownClass, std::format("Serialized class '{}' is unavailable. Enable its required plugin and restart, or restore its native provider, before editing or saving this package.", Descriptor.Export->ClassName)}, Descriptor.Path);
				}
				DObject* Outer = Descriptor.OuterId == 0 ? static_cast<DObject*>(Package)
					: Objects[static_cast<size_t>(Descriptor.OuterId - 1)];
				const bool bResumed = bool(Application.Work);
				TStrongObjectPtr<DObject> Handoff;
				DObject* Object = nullptr;
				if (auto Work = std::move(Application.Work))
				{
					if (Work->Consume(Load))
					{
						if (Load.IsError()) return;
						Handoff = Work->Access->RegisterConstructed();
						if (!Handoff) return Load.Fail(UnifiedError::FError{AssetLoadErrors::AlreadyExists,
							"Export identity changed during construction."}, Descriptor.Path);
						Object = Handoff.Get();
					}
				}
				if (!Object) Object = FindExistingInner(Outer, Descriptor.Export->ObjectName, Scope);
				if (Object && Object->GetClass() != Class)
				{
					return Load.Fail(UnifiedError::FError{Durin::AssetLoadErrors::TypeMismatch, "Existing default inner has a different class."}, Descriptor.Path);
				}
				if (!Object)
				{
					FStaticConstructObjectParameters Parameters{
						Class, Outer, FName(Descriptor.Export->ObjectName), Class->GetStructureSize(),
						Descriptor.Export->ObjectFlags};
					Parameters.Purpose = EObjectConstructionPurpose::AssetLoad;
					if (!bResumed && Application.Issue(Lanes, ELoadingOperation::Construct, Class, Outer))
					{
						auto* Work = Application.Work.get();
						Work->Launch<ELoadingOperation::Construct>(*Lanes, Application.Linker.Metadata.PackagePath, Index, Class,
							[Work, Parameters] { return Work->Access->TryConstruct(Parameters.Name, Parameters.Flags); });
						Application.bYielded = true;
						return;
					}
					Object = StaticConstructObject(Parameters);
					if (Object) DObjectForceRegistration(Object);
				}
				else if (!Handoff && !Application.IsExisting(Object))
				{
					// The outer constructor may have created this default subobject already.
					Object->ClearFlags(EObjectFlags::Standalone | EObjectFlags::Transactional | EObjectFlags::Public);
					Object->SetFlags(Descriptor.Export->ObjectFlags);
				}
				if (!Object)
				{
					return Load.Fail(UnifiedError::FError{Durin::AssetLoadErrors::InvalidObjectGraph, "Object construction failed."}, Descriptor.Path);
				}
				Objects[Index] = Object;
				if (Pinned.insert(Object).second)
				{
					const size_t Begin = Pins.size();
					Pins.emplace_back(Object);
					for (size_t PinIndex = Begin; PinIndex < Pins.size(); ++PinIndex)
						for (DObject* Child : GDObjectArray.GetObjectsWithOuter(Pins[PinIndex].Get(), EObjectQueryScope::IncludeUnpublished))
							if (Pinned.insert(Child).second) Pins.emplace_back(Child);
				}
			}
			Application.bYielded = Index != Exports.size();
			if (!Application.bYielded) Pinned.clear();
		}

		auto FPackageLinkerLoader::InitializePreload(const FLinkerLoadOptions& Options, FPackageLoadBindings InBindings) -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
			if (Load.IsError()) return;
			const auto& PackagePath = Linker.Metadata.PackagePath;
			if (!Options.bCooked)
			{
				FScopedObjectLoadPhase DefaultsTiming(PackagePath, EObjectLoadPhase::InitDefaults, Objects.size());
				std::vector<DClass*> Classes;
				std::unordered_map<const DObject*, size_t> ExportIndices;
				std::unordered_set<DObject*> NeedsDefaults;
				for (size_t Index = 0; Index < Objects.size(); ++Index)
				{
					ExportIndices.emplace(Objects[Index], Index);
					if (Exports[Index].Export->bUseClassDefaults && !IsExisting(Objects[Index]))
					{
						NeedsDefaults.insert(Objects[Index]);
						Classes.push_back(Objects[Index]->GetClass());
					}
				}
				if (![&] {
					FScopedObjectLoadPhase Timing(PackagePath, EObjectLoadPhase::CreateClassDefaults, Classes.size());
					return Private::CreateClassDefaultObjectsForBatch(Classes);
				}())
					return Load.Fail(Durin::UnifiedError::FError{Durin::AssetLoadErrors::InvalidObjectGraph, "Default object initialization failed."});
				std::vector<size_t> Matched;
				for (DObject* Root : Objects)
				{
					if (!NeedsDefaults.contains(Root)) continue;
					const DObject* Default = Root->GetClass()->GetDefaultObject();
					std::optional<FScopedObjectLoadPhase> MatchTiming(std::in_place,
						PackagePath, EObjectLoadPhase::MatchDefaultSubobjects, 1);
					FDefaultObjectGraphMap Graph;
					FDefaultObjectGraphDiagnostic GraphDiagnostic;
					if (!Default || !Graph.Build(Default, Root, &GraphDiagnostic))
						return Load.Fail(Durin::UnifiedError::FError{Durin::AssetLoadErrors::InvalidObjectGraph, "Cannot pair loaded object defaults: " + GraphDiagnostic.LogicalPath});
					// The graph also contains constructor-only subobjects. Keep only
					// disk exports and preserve export order when copying defaults.
					std::unordered_map<DObject*, DObject*> References;
					Matched.clear();
					for (const auto& [Instance, Template] : Graph.GetInstanceTemplates())
					{
						const auto It = ExportIndices.find(Instance);
						if (It == ExportIndices.end()) continue;
						auto* Object = Objects[It->second];
						References.emplace(const_cast<DObject*>(Template), Object);
						if (NeedsDefaults.contains(Object)) Matched.push_back(It->second);
					}
					std::ranges::sort(Matched);
					MatchTiming.reset();
					for (size_t Index : Matched)
					{
						auto* Object = Objects[Index];
						FScopedObjectLoadPhase CopyTiming(PackagePath, EObjectLoadPhase::CopyDefaultProperties, 1);
						const auto CopyResult = InitializeObjectFromDefaults(Graph.FindTemplate(Object), Object, References);
						if (!CopyResult)
							return Load.Fail(Durin::UnifiedError::FError{Durin::AssetLoadErrors::InvalidObjectGraph, "Cannot initialize loaded defaults: " + ToString(CopyResult.error())});
						NeedsDefaults.erase(Object);
					}
				}
			}
			{
				FScopedObjectLoadPhase VersionsTiming(PackagePath, EObjectLoadPhase::RestoreCustomVersions, Objects.size());
				std::vector<std::pair<FGuid, int32>> LoadedCustomVersions;
				for (const ObjectPackage::FCustomVersion& Version : Linker.Metadata.CustomVersions)
				{
					LoadedCustomVersions.emplace_back(Version.Guid, Version.Version);
				}
				for (DObject* Object : Objects)
					if (!IsExisting(Object)) Object->SetLoadedCustomVersions(LoadedCustomVersions);
			}
			Bindings = std::move(InBindings);
			for (size_t Index = 0; Index < Objects.size(); ++Index)
			{
				Exports[Index].bNeedsLoad = !IsExisting(Objects[Index]);
				if (!ObjectLoadBindings.emplace(Objects[Index], FObjectLoadBinding{this, Index}).second)
					return Load.Fail(UnifiedError::FError{AssetLoadErrors::InvalidObjectGraph, "Object already has a package loader binding."});
			}
		}

		auto FPackageLinkerLoader::DetachExports() -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
			for (DObject* Object : Objects)
			{
				const auto It = ObjectLoadBindings.find(Object);
				if (It != ObjectLoadBindings.end() && It->second.Loader == this) ObjectLoadBindings.erase(It);
			}
		}

		auto FPackageLinkerLoader::PreloadExport(size_t Index, FExportLanes* Lanes) -> void
		{
			if (Lanes && Work)
			{
				auto Finished = std::move(Work);
				if (!Finished->Consume(Load) && !Load.IsError()) Load.SerializeValues(*Finished->Read);
				Load.FinishExport(*Finished->Read);
				return;
			}
			if (Load.IsError() || !Exports[Index].bNeedsLoad) return;
			// Clearing before recursion is UE's NeedLoad cycle break. Completion is
			// established by returning from the package's synchronous export traversal.
			Exports[Index].bNeedsLoad = false;
			DObject* Object = Objects[Index];
			Preload(Object->GetOuter());
			if (Load.IsError()) return;
			if (IsCancelled && IsCancelled())
				return Load.Fail(UnifiedError::FError{AssetLoadErrors::Cancelled, "Package graph preparation cancelled."}, Exports[Index].Path);
			const FPackageOverrideRestore Restore = [this, Index](FPackageLoadContext&, std::unique_ptr<FOverriddenPropertyRestoreContext> Evidence) {
				RestoreOverrides(Index, std::move(Evidence));
			};
			if (Issue(Lanes, ELoadingOperation::Restore, Object->GetClass(), Object))
			{
				Work->Read = Load.BeginExport(*Object, Exports[Index].Export->Properties, Linker, Objects, Bindings,
					Context, Context.bCooking ? FPackageOverrideRestore{} : Restore);
				auto* Pending = Work.get();
				Work->Launch<ELoadingOperation::Restore>(*Lanes, Linker.Metadata.PackagePath, Index, Object->GetClass(), [this, Pending] {
					Load.SerializeValues(*Pending->Read);
				});
				bYielded = true;
				return;
			}
			Load.SerializeExport(*Object, Exports[Index].Export->Properties, Linker, Objects, Bindings, Context,
				Context.bCooking ? FPackageOverrideRestore{} : Restore);
		}

		auto FPackageLinkerLoader::RestoreOverrides(size_t ObjectIndex, std::unique_ptr<FOverriddenPropertyRestoreContext> Restoration) -> void
		{
			const auto& PackagePath = Linker.Metadata.PackagePath;
			const auto& Export = Exports[ObjectIndex];
			if (IsCancelled && IsCancelled())
				return Load.Fail(UnifiedError::FError{AssetLoadErrors::Cancelled, "Package graph preparation cancelled."}, Export.Path);
			FScopedObjectLoadPhase EditorTiming(PackagePath, EObjectLoadPhase::RestoreEditorState, 1, Export.Export->Properties.size());
			FScopedObjectLoadPhase ApplyLedgerTiming(PackagePath, EObjectLoadPhase::ApplyOverrideLedger, 1,
				Restoration ? Restoration->GetCandidateCount() : 0);
			FAuthoredOverrideDiagnostic LedgerDiagnostic;
			const auto Reason = Restoration ? Restoration->GetFallbackReason() : EOverrideRestoreFallbackReason::ArchiveFailure;
			const auto PathVisits = Restoration && FObjectLoadTimingSession::IsActive() ? Restoration->GetPathVisits() : 0;
			const bool bRestored = FOverridableManager::RestoreOverriddenPropertyOperation(std::move(Restoration), &LedgerDiagnostic);
			FObjectLoadTimingSession::RecordOverrideRestoration(PackagePath, Reason == EOverrideRestoreFallbackReason::None, Reason, PathVisits);
			if (!bRestored)
			{
				return Load.Fail(UnifiedError::FError{Durin::PackageReadErrors::CorruptFile, "Could not restore authored intent."}, LedgerDiagnostic.LogicalPath);
			}
			return;
		}

		auto PreloadLinkerExports(FPackageLinkerLoader& Loader, FExportLanes* Lanes = nullptr) -> void
		{
			uint64 PropertyCount = 0;
			if (FObjectLoadTimingSession::IsActive())
				for (const auto& Export : Loader.Exports) PropertyCount += Export.Export->Properties.size();
			FScopedObjectLoadPhase Phase(Loader.Linker.Metadata.PackagePath, EObjectLoadPhase::Preload, Loader.Objects.size(), PropertyCount);
			auto& Index = Loader.PreloadIndex;
			const auto End = Lanes ? std::min(Loader.Objects.size(), Index + ExportsPerSlice) : Loader.Objects.size();
			Loader.bYielded = false;
			for (; Index < End; ++Index)
			{
				Loader.PreloadExport(Index, Lanes);
				if (Loader.bYielded || Loader.Load.IsError()) return;
			}
			Loader.bYielded = Index != Loader.Objects.size();
			Loader.Compatibility.DiscardedFieldCount = Loader.Load.DiscardedFieldCount;
		}

	}

	auto PreloadPackageObject(FPackageLoadContext& Load, DObject* Object) -> void
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (Load.IsError() || !Object) return;
		const auto It = ObjectLoadBindings.find(Object);
		if (It == ObjectLoadBindings.end()) return;
		const auto Binding = It->second;
		Binding.Loader->PreloadExport(Binding.ExportIndex);
		if (Binding.Loader->Load.IsError()) Load.Fail(Binding.Loader->Load.GetError());
	}

	struct FPreparedPackageGraph::FState
	{
		DPackage* Package = nullptr;
		std::vector<TStrongObjectPtr<DObject>> Pins;
		FPreparedPackageResource Storage;

		~FState()
		{
			if (Package && Package->IsGraphPrivate()) MarkObjectHierarchyAsGarbage(Package);
		}
	};

	FPreparedPackageGraph::FPreparedPackageGraph() = default;
	FPreparedPackageGraph::~FPreparedPackageGraph() = default;
	FPreparedPackageGraph::FPreparedPackageGraph(FPreparedPackageGraph&&) noexcept = default;
	auto FPreparedPackageGraph::operator=(FPreparedPackageGraph&&) noexcept -> FPreparedPackageGraph& = default;
	auto FPreparedPackageGraph::GetPackage() const -> DPackage* { return State ? State->Package : nullptr; }
	auto FPreparedPackageGraph::GetStorage() const -> const FPreparedPackageResource& { require(State); return State->Storage; }

	namespace
	{
		auto ValidateLoadedObject(const DObject& Object, const FObjectGraphLoadContext& Context) -> FLinkerResult
		{
			const auto Validation = Object.ValidateLoadedObjectGraph(Context);
			if (!Validation)
				return std::unexpected(UnifiedError::FError{AssetLoadErrors::InvalidObjectGraph, std::format(
					"Loaded graph '{}': {}", Object.GetObjectPath(), ToString(Validation.error()))});
			return {};
		}

		auto ValidateLoadedGraphs(std::span<DObject* const> Objects, const FObjectGraphLoadContext& Context) -> FLinkerResult
		{
			FAssetLiveLoadGuard Guard(true);
			for (const DObject* Object : Objects)
				if (auto Result = ValidateLoadedObject(*Object, Context); !Result) return Result;
			if (Guard.WasRejected()) return std::unexpected(FAssetLiveLoadGuard::RejectionError());
			return {};
		}
	}

	auto PreparePackageGraphs(std::span<const FPackageGraphSource> Sources,
		const FPackageGraphPrepareOptions& Options, std::vector<FPreparedPackageGraph>& Out)
		-> FPackageGraphPrepareResult
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		using S = EPackageGraphPrepareStatus;
		using R = EPackageGraphPrepareReason;
		static bool bPreparing = false;
		if (bPreparing) return {.Status = S::Busy, .Reason = R::Reentrant};
		if (!FAssetRuntimeState::Get().GetLoadService().IsIdle())
			return {.Status = S::Busy, .Reason = R::LoadServiceBusy};
		struct FExecutionScope
		{
			bool& Active;
			explicit FExecutionScope(bool& InActive) : Active(InActive) { Active = true; }
			~FExecutionScope() { Active = false; }
		} Execution(bPreparing);
		if (Sources.empty() || Sources.size() > Options.MaximumPackages)
			return {.Status = S::BudgetExceeded, .Reason = R::PackageBudget, .Actual = Sources.size(), .Maximum = Options.MaximumPackages};
		bool bCancelled = false;
		auto Cancelled = [&]() {
			bCancelled = bCancelled || (Options.IsCancelled && Options.IsCancelled());
			return bCancelled;
		};
		FPackagePath CurrentPath;
		try
		{
			uint64 RetainedBytes = 0;
			for (const auto& Source : Sources)
			{
				if (Source.Storage.GetRetainedBytes() > Options.MaximumRetainedBytes - RetainedBytes)
					return {.Status = S::BudgetExceeded, .PackagePath = Source.PackagePath, .Reason = R::RetainedByteBudget, .Actual = Source.Storage.GetRetainedBytes(), .Maximum = Options.MaximumRetainedBytes - RetainedBytes};
				RetainedBytes += Source.Storage.GetRetainedBytes();
			}
			std::vector<FPreparedPackageGraph> Candidates(Sources.size());
			// Reverse destruction detaches loaders before private graphs are retired.
			std::vector<FPackageLinkerLoader> Applications(Sources.size());
			uint64 ObjectCount = 0;
			// Validate the entire batch before invoking any asset constructor.
			for (size_t Index = 0; Index < Sources.size(); ++Index)
			{
				const auto& Source = Sources[Index];
				CurrentPath = Source.PackagePath;
				if (Cancelled()) return {.Status = S::Cancelled, .PackagePath = CurrentPath, .Reason = R::Cancelled};
				if (!CurrentPath.IsValid() || Source.Storage.GetMainBytes().IsEmpty())
					return {.Status = S::InvalidClosure, .PackagePath = CurrentPath, .Reason = R::InvalidSource};
				if (IsAssetRegistryProjectionFenced(CurrentPath))
					return {.Status = S::Busy, .PackagePath = CurrentPath, .Reason = R::ProjectionFenced};
				// An ordinary external load may recurse into the replacement set.
				// Require its live skeletons so that recursion cannot publish a target.
				if (Options.DependencyLoadScope && !FindResidentPackage(CurrentPath))
					return {.Status = S::Unsupported, .PackagePath = CurrentPath, .Reason = R::ResidentTargetRequired};
				for (size_t Previous = 0; Previous < Index; ++Previous)
					if (Sources[Previous].PackagePath == CurrentPath)
						return {.Status = S::InvalidClosure, .PackagePath = CurrentPath, .Reason = R::DuplicatePackage};
				auto& Application = Applications[Index];
				ObjectPackage::FPackageReaderResult ReaderDiagnostic;
				const auto& Bulk = Source.Storage.GetBulkResource();
				if (!(ReaderDiagnostic = ObjectPackage::ReadPackageMetadata(Source.Storage.GetMainBytes(),
					Bulk ? Bulk->GetSegmentExtent() : 0, CurrentPath, Application.Linker)))
					return {.Status = S::InvalidClosure, .PackagePath = CurrentPath, .Reason = R::Reader, .Cause = UnifiedError::FError{ReaderDiagnostic.Reason == ObjectPackage::EPackageReaderReason::UnsupportedVersion
						? PackageReadErrors::UnsupportedVersion : PackageReadErrors::CorruptFile, ObjectPackage::FormatPackageError(ReaderDiagnostic)}};
				ValidateLinker(Application, {});
				if (Application.Load.IsError())
					return {.Status = S::InvalidClosure, .PackagePath = CurrentPath, .Reason = R::LinkerValidation, .Cause = Application.Load.GetError()};
				if (ObjectCount >= Options.MaximumObjects
					|| Application.Exports.size() > Options.MaximumObjects - ObjectCount - 1)
					return {.Status = S::BudgetExceeded, .PackagePath = CurrentPath, .Reason = R::ObjectBudget, .Actual = Application.Exports.size() + 1, .Maximum = Options.MaximumObjects - ObjectCount};
				ObjectCount += Application.Exports.size() + 1;
				for (const auto& Export : Application.Exports)
				{
					DClass* Class = Export.Class;
					if (!std::ranges::contains(Options.AdmittedClasses, Class))
						return {.Status = S::Unsupported, .PackagePath = CurrentPath, .Reason = R::ClassNotAdmitted, .Subject = Export.Export->ClassName};
				}
			}
			// Admit external residency before constructing any candidate. Only the
			// supplied scope may own new loads; callers retain it even on failure.
			std::vector<std::pair<FPackagePath, DPackage*>> ExternalPackages;
			std::vector<TStrongObjectPtr<DObject>> ExternalPins;
			for (const auto& Application : Applications)
			{
				for (const auto& Path : Application.LiveDependencies)
				{
					CurrentPath = Application.Linker.Metadata.PackagePath;
					if (Cancelled()) return {.Status = S::Cancelled, .PackagePath = Application.Linker.Metadata.PackagePath, .Reason = R::Cancelled};
					if (IsAssetRegistryProjectionFenced(Path))
						return {.Status = S::Busy, .PackagePath = Path, .Reason = R::DependencyProjectionFenced};
					if (std::ranges::contains(Sources, Path, &FPackageGraphSource::PackagePath)) continue;
					if (std::ranges::contains(ExternalPackages, Path, &std::pair<FPackagePath, DPackage*>::first)) continue;
					DPackage* Package = FindPackage(Path.GetView());
					if (!Package && Options.DependencyLoadScope)
					{
						if (IsPackageLoading(Path)) return {.Status = S::Busy, .PackagePath = Path, .Reason = R::DependencyLoad};
						const auto Result = Options.DependencyLoadScope->LoadPackageDetailed(Path);
						Package = Result.value_or(nullptr);
						if (!Result) return {.Status = S::MissingDependency, .PackagePath = Path, .Reason = R::DependencyLoad, .Cause = Result.error()};
					}
					if (!Package) return {.Status = S::MissingDependency, .PackagePath = Application.Linker.Metadata.PackagePath, .Reason = R::DependencyNotResident, .Subject = Path.ToString()};
					ExternalPackages.emplace_back(Path, Package);
					const size_t Begin = ExternalPins.size();
					ExternalPins.emplace_back(Package);
					for (size_t PinIndex = Begin; PinIndex < ExternalPins.size(); ++PinIndex)
						for (DObject* Child : GDObjectArray.GetObjectsWithOuter(ExternalPins[PinIndex].Get(), EObjectQueryScope::LiveOnly))
							ExternalPins.emplace_back(Child);
				}
			}
			// Explicit external loads have finished. Constructors, serializers and
			// migration callbacks must now use only the admitted bindings. A callback
			// that ignores a rejected live operation still invalidates the batch.
			FAssetLiveLoadGuard LiveLoadGuard(true);
			ObjectCount = 0;
			for (size_t Index = 0; Index < Applications.size(); ++Index)
			{
				auto& Application = Applications[Index];
				CurrentPath = Application.Linker.Metadata.PackagePath;
				if (Cancelled()) return {.Status = S::Cancelled, .PackagePath = CurrentPath, .Reason = R::Cancelled};
				auto& State = Candidates[Index].State;
				State = std::make_unique<FPreparedPackageGraph::FState>();
				State->Storage = Sources[Index].Storage;
				State->Package = CreatePreparedPackage(CurrentPath);
				if (!State->Package)
					return {.Status = S::InvalidClosure, .PackagePath = CurrentPath, .Reason = R::PackageConstruction};
				State->Pins.emplace_back(State->Package);
				Application.Package = State->Package;
#if DURIN_WITH_EDITORONLY_DATA
				if (!Application.Linker.Thumbnails.empty())
					Application.Package->SetThumbnailMap(std::make_unique<FThumbnailMap>(std::move(Application.Linker.Thumbnails)));
#endif
				Application.Objects.resize(Application.Exports.size());
				Application.IsCancelled = Cancelled;
				CreateLinkerSkeleton(Application, State->Pins);
				if (Application.Load.IsError())
					return {.Status = bCancelled ? S::Cancelled : S::InvalidClosure, .PackagePath = CurrentPath, .Reason = R::Skeleton, .Cause = Application.Load.GetError()};
				if (State->Pins.size() > Options.MaximumObjects - ObjectCount)
					return {.Status = S::BudgetExceeded, .PackagePath = CurrentPath, .Reason = R::DefaultInnerBudget, .Actual = State->Pins.size(), .Maximum = Options.MaximumObjects - ObjectCount};
				ObjectCount += State->Pins.size();
				State->Pins.insert(State->Pins.end(), ExternalPins.begin(), ExternalPins.end());
			}
			auto Resolve = [&](const FSoftObjectPath& Path, DObject*& Object) -> std::expected<void, Durin::UnifiedError::FError> {
				Object = nullptr;
				DPackage* Package = nullptr;
				for (const auto& Application : Applications)
					if (Application.Linker.Metadata.PackagePath == Path.GetPackagePath()) Package = Application.Package;
				if (!Package)
					for (const auto& External : ExternalPackages)
						if (External.first == Path.GetPackagePath()) Package = External.second;
				if (!Package) return std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::MissingDependency, "Object reference has no admitted package binding."});
				constexpr auto Scope = EObjectQueryScope::IncludeUnpublished;
				Object = GDObjectArray.FindObjectWithOuter(Package, FName(Path.GetAssetPath().GetAssetName()), Scope);
				for (const auto Name : Path.GetSubobjectNames())
				{
					if (!Object) break;
					Object = GDObjectArray.FindObjectWithOuter(Object, FName(Name), Scope);
				}
				return Object ? std::expected<void, Durin::UnifiedError::FError>{} : std::expected<void, Durin::UnifiedError::FError>{std::unexpected(Durin::UnifiedError::FError{Durin::AssetLoadErrors::MissingDependency, "Admitted package has no matching object."})};
			};
			for (size_t Index = 0; Index < Applications.size(); ++Index)
			{
				auto& Application = Applications[Index];
				CurrentPath = Application.Linker.Metadata.PackagePath;
				const FPackageLoadBindings Bindings{Sources[Index].Storage.GetBulkResource(), Resolve};
				Application.InitializePreload({}, Bindings);
				if (Application.Load.IsError())
					return {.Status = bCancelled ? S::Cancelled : S::InvalidClosure, .PackagePath = CurrentPath, .Reason = R::ApplyValues, .Cause = Application.Load.GetError()};
			}
			for (size_t Index = 0; Index < Applications.size(); ++Index)
			{
				auto& Application = Applications[Index];
				CurrentPath = Application.Linker.Metadata.PackagePath;
				PreloadLinkerExports(Application);
				if (Application.Load.IsError())
					return {.Status = bCancelled ? S::Cancelled : S::InvalidClosure, .PackagePath = CurrentPath, .Reason = R::ApplyValues, .Cause = Application.Load.GetError()};
				Application.Package->RecordDiskExports(FPackageExportSnapshot(Application.Objects), Sources[Index].Storage.GetMainDigest(), Application.Linker.Metadata.Summary.PackageFlags);
				Application.Package->ClearDirty();
				Application.Package->SetCanonicalResaveRecommended(Application.Package->IsCanonicalResaveRecommended()
					|| Application.Compatibility.CanonicalizedIdentityCount != 0
					|| Application.Compatibility.DeprecatedFieldRouteCount != 0 || Application.Compatibility.DiscardedFieldCount != 0);
				Application.Compatibility.TransferAudit();
			}
			// Cross-package references in this prepared batch now see restored values.
			for (const auto& Application : Applications)
			{
				CurrentPath = Application.Linker.Metadata.PackagePath;
				if (auto Result = ValidateLoadedGraphs(Application.Objects, {.bPrivateGraph = true}); !Result)
					return {.Status = S::InvalidClosure, .PackagePath = CurrentPath, .Reason = R::GraphValidation, .Cause = Result.error()};
			}
			for (const auto& Source : Sources)
			{
				CurrentPath = Source.PackagePath;
				if (auto Result = Source.Storage.Revalidate(Cancelled); !Result)
					return {.Status = Result.error().Code == EPreparedPackageResourceError::Cancelled ? S::Cancelled : S::Stale,
						.PackagePath = CurrentPath, .Reason = R::ResourceRevalidation,
						.Cause = UnifiedError::FError{Result.error().Code == EPreparedPackageResourceError::Cancelled
							? AssetLoadErrors::Cancelled : AssetLoadErrors::StaleData, FormatPreparedPackageResourceError(Result.error())}};
			}
			for (const auto& Source : Sources)
				if (IsAssetRegistryProjectionFenced(Source.PackagePath))
					return {.Status = S::Busy, .PackagePath = Source.PackagePath, .Reason = R::ProjectionFenced};
			for (const auto& [Path, Package] : ExternalPackages)
			{
				if (IsAssetRegistryProjectionFenced(Path))
					return {.Status = S::Busy, .PackagePath = Path, .Reason = R::DependencyProjectionFenced};
				if (FindPackage(Path.GetView()) != Package)
					return {.Status = S::Stale, .PackagePath = Path, .Reason = R::DependencyIdentityChanged};
			}
			if (LiveLoadGuard.WasRejected())
				return {.Status = S::Unsupported, .PackagePath = CurrentPath, .Reason = R::LiveOperationRejected,
					.Cause = FAssetLiveLoadGuard::RejectionError()};
			Out = std::move(Candidates);
			return {};
		}
		catch (const std::bad_alloc&)
		{
			return {.Status = S::BudgetExceeded, .PackagePath = CurrentPath, .Reason = R::Allocation};
		}
		catch (...)
		{
			return {.Status = S::InvalidClosure, .PackagePath = CurrentPath, .Reason = R::CallbackException};
		}
	}

	struct FLinkerEvents
	{
		// Keep exports pinned until the loader has joined any outstanding task.
		std::vector<TStrongObjectPtr<DObject>> Pins;
		FPackageLinkerLoader Application;
		size_t ValidationIndex = 0;
		size_t PostLoadIndex = 0;
		FXxHash128 MainDigest{};
		bool bCooked = false;
		bool bPrivate = false;
		bool bScheduled = false;
	};

	auto SetExportHooksForTests(FExportTestHooks Hooks) -> void { ExportHooks = std::move(Hooks); }

	auto HasPendingExports(const FLinkerEvents& Events) -> bool { return Events.Application.bYielded; }
	auto CanAdvanceExports(const FLinkerEvents& Events) -> bool
	{
		return !Events.Application.Work || Events.Application.Work->Done.IsTriggered();
	}

	auto MakeLinkerEvents() -> std::shared_ptr<FLinkerEvents> { return std::make_shared<FLinkerEvents>(); }

	auto PrepareLinker(FLinkerEvents& Events, ObjectPackage::FLinkerTables Linker, bool bCooked) -> FLinkerResult
	{
		auto& Application = Events.Application;
		Events.bCooked = bCooked;
		Application.Linker = std::move(Linker);
		ValidateLinker(Application, {.bCooked = bCooked});
		if (Application.Load.IsError()) return std::unexpected(Application.Load.GetError());
		return {};
	}

	auto GetLinkerTables(const FLinkerEvents& Events) -> const ObjectPackage::FLinkerTables&
	{
		return Events.Application.Linker;
	}

	auto PreloadExports(FLinkerEvents& Events, FExportLanes* Lanes) -> FLinkerResult
	{
		auto& Application = Events.Application;
		FAssetLiveLoadGuard Guard(Events.bScheduled);
		PreloadLinkerExports(Application, Lanes);
		if (Application.bYielded && !Guard.WasRejected()) return {};
		Application.DetachExports();
		if (Guard.WasRejected()) return std::unexpected(FAssetLiveLoadGuard::RejectionError());
		if (Application.Load.IsError()) return std::unexpected(Application.Load.GetError());
		return {};
	}

	auto ValidateExports(FLinkerEvents& Events, FExportLanes* Lanes) -> FLinkerResult
	{
		auto& Loader = Events.Application;
		const FObjectGraphLoadContext Context{.bCooked = Events.bCooked, .bPrivateGraph = Events.bPrivate};
		FScopedObjectLoadPhase Timing(Loader.Linker.Metadata.PackagePath,
			EObjectLoadPhase::ValidateLoadedGraph, Events.ValidationIndex == 0 && !Loader.Work ? Loader.Objects.size() : 0);
		FAssetLiveLoadGuard Guard(true);
		Loader.bYielded = false;
		auto& Index = Events.ValidationIndex;
		for (; Index < Loader.Objects.size(); ++Index)
		{
			auto* Object = Loader.Objects[Index];
			if (auto Finished = std::move(Loader.Work))
			{
				const bool bRan = Finished->Consume(Loader.Load);
				if (Loader.Load.IsError()) return std::unexpected(Loader.Load.GetError());
				if (bRan) continue;
			}
			else if (Loader.Issue(Lanes, ELoadingOperation::Validate, Object->GetClass(), Object))
			{
				Loader.Work->Launch<ELoadingOperation::Validate>(*Lanes, Loader.Linker.Metadata.PackagePath,
					Index, Object->GetClass(), [&Loader, Object, Context] {
						if (auto Result = ValidateLoadedObject(*Object, Context); !Result)
							Loader.Load.Fail(std::move(Result.error()));
					});
				Loader.bYielded = true;
				return {};
			}
			DURIN_PROFILE_CPU_ZONE_NAMED("Asset.ValidateExport");
			DURIN_PROFILE_CPU_ZONE_TEXT(Object->GetClass()->GetQualifiedName().ToString());
			if (auto Result = ValidateLoadedObject(*Object, Context); !Result) return Result;
			if (Guard.WasRejected()) return std::unexpected(FAssetLiveLoadGuard::RejectionError());
		}
		return {};
	}

	static auto BeginPostLoad(FLinkerEvents& Events) -> void
	{
		auto& Application = Events.Application;
		auto* Package = Application.Package;
		auto& Objects = Application.Objects;
		const auto& Metadata = Application.Linker.Metadata;
		const bool bRestoring = Application.ExistingObjects != nullptr;
#if DURIN_WITH_EDITORONLY_DATA
		auto& Thumbnails = Application.Linker.Thumbnails;
		if (!bRestoring)
			Package->SetThumbnailMap(Thumbnails.empty() ? nullptr : std::make_unique<FThumbnailMap>(std::move(Thumbnails)));
#endif
		Package->RecordDiskExports(FPackageExportSnapshot(Objects), Events.MainDigest, Metadata.Summary.PackageFlags);
		if (!bRestoring) Package->ClearDirty();
		for (auto* Object : Objects)
			if (!Application.IsExisting(Object)) Object->MarkPendingPostLoad();
	}

	auto PostLoadExports(FLinkerEvents& Events, FExportLanes* Lanes) -> FLinkerResult
	{
		auto& Loader = Events.Application;
		auto& Index = Events.PostLoadIndex;
		if (!Index) BeginPostLoad(Events);
		if (!Lanes) return {};
		Loader.bYielded = false;
		if (auto Finished = std::move(Loader.Work))
		{
			Finished->Consume(Loader.Load);
			if (Loader.Load.IsError()) return std::unexpected(Loader.Load.GetError());
		}
		// Advance before dispatch. If GC declines the borrow, the object's
		// pending bit still admits it to the owner pass without resubmission.
		while (Index < Loader.Objects.size())
		{
			const auto ExportIndex = Loader.Objects.size() - Index - 1;
			++Index;
			auto* Object = Loader.Objects[ExportIndex];
			if (Loader.IsExisting(Object) || !Loader.Issue(Lanes, ELoadingOperation::PostLoad, Object->GetClass(), Object))
				continue;
			Loader.Work->Launch<ELoadingOperation::PostLoad>(*Lanes, Loader.Linker.Metadata.PackagePath,
				ExportIndex, Object->GetClass(), [Object] { Object->ConditionalPostLoad(); });
			Loader.bYielded = true;
			break;
		}
		return {};
	}

	auto DeferredPostLoadExports(FLinkerEvents& Events) -> void
	{
		auto& Application = Events.Application;
		auto* Package = Application.Package;
		FScopedObjectLoadPhase Timing(Application.Linker.Metadata.PackagePath, EObjectLoadPhase::PostLoad, Application.Objects.size());
		for (size_t Reverse = Application.Objects.size(); Reverse > 0; --Reverse)
			Application.Objects[Reverse - 1]->ConditionalPostLoad();
		auto& Report = Application.Compatibility;
		Package->SetCanonicalResaveRecommended(Package->IsCanonicalResaveRecommended()
			|| Report.CanonicalizedIdentityCount != 0
			|| Report.DeprecatedFieldRouteCount != 0 || Report.DiscardedFieldCount != 0);
		Report.TransferAudit();
	}

	auto TakeExportPins(FLinkerEvents& Events) -> std::vector<TStrongObjectPtr<DObject>>
	{
		return std::move(Events.Pins);
	}

	static auto ApplyLinker(FLinkerEvents& Events, DPackage*& OutPackage, const FLinkerLoadOptions& Options,
		const FBoundImports* ScheduledImports, FExportLanes* Lanes = nullptr) -> FLinkerResult
	{
		const bool bScheduled = ScheduledImports != nullptr;
		auto& Application = Events.Application;
		auto& Exports = Application.Exports;
		auto& Objects = Application.Objects;
		const auto& PackagePath = Application.Linker.Metadata.PackagePath;
		Events.MainDigest = Options.MainDigest;
		Events.bPrivate = Options.bPrivateGraph;
		Events.bScheduled = bScheduled;
		FAssetLiveLoadGuard LiveLoadGuard(Options.DependencyLoadPolicy
			&& Options.DependencyLoadPolicy->bRejectImplicitLiveLoads);
		DPackage* Package = bScheduled ? OutPackage : Options.ExistingPackage ? Options.ExistingPackage
			: Options.bPrivateGraph ? CreatePreparedPackage(PackagePath) : CreatePackage(PackagePath);
		if (!Package)
		{
			return LinkerApplyError(UnifiedError::FError{Durin::AssetLoadErrors::InvalidObjectGraph, "Could not allocate the package skeleton."});
		}
		bool bSkeletonPublished = false;
		bool bFinalized = false;
		auto Rollback = [&]() {
			if (std::exchange(bFinalized, true)) return;
			// Detach routes before rollback callbacks or graph retirement can run.
			Application.DetachExports();
			std::exception_ptr Failure;
			auto Cleanup = [&](auto&& Work) {
				try { Work(); }
				catch (...) { if (!Failure) Failure = std::current_exception(); }
			};
			Cleanup([&] {
				if (bSkeletonPublished && Options.OnSkeletonRollback)
					Options.OnSkeletonRollback(Package);
			});
			Cleanup([&] {
				if (!bScheduled && !Options.ExistingPackage)
				{
					MarkObjectHierarchyAsGarbage(Package);
					if (Package->IsAssetPackage()) Package->RetireGarbageRegistration();
				}
			});
			Cleanup([&] {
				if (Options.DependencyLoadPolicy && Options.DependencyLoadPolicy->Rollback) Options.DependencyLoadPolicy->Rollback();
			});
			if (Failure) std::rethrow_exception(Failure);
		};

		struct FScopedRollback
		{
			decltype(Rollback)& Execute;
			~FScopedRollback()
			{
				try { Execute(); }
				catch (...) { /* Preserve an in-flight callback exception during cleanup. */ }
			}
		} Scope{Rollback};

		// Install loose resources only once a live package owns their retirement.
		auto& BulkResource = Application.Bindings.BulkResource;
		if (Objects.empty())
		{
			BulkResource = Options.BulkResource;
			if (Options.ValidatedBulk || !Options.LooseBulkPath.empty())
			{
				FScopedObjectLoadPhase BulkPhase(PackagePath, EObjectLoadPhase::InspectBulk);
				const auto& Summary = Application.Linker.Metadata.Summary;
				auto Registration = Options.ValidatedBulk
					? Options.ValidatedBulk->Register(GetPackageResourceManager(), PackagePath.ToString())
					: GetPackageResourceManager().RegisterLoosePackage(
						PackagePath.ToString(), std::filesystem::path(Options.LooseBulkPath),
						{Summary.BulkDataSize, Summary.BulkDataHash}, TaggedPackage::CollectBulkEntries(Application.Linker));
				if (!Registration)
				{
					const auto& Failure = Registration.error();
					if (Options.ExistingPackage && Failure.Code == EPackageResourceRegistrationError::InvalidGeneration)
						return LinkerApplyError(UnifiedError::FError{AssetLoadErrors::StaleData, "Bulk companion changed. Reload the full package."});
					return LinkerApplyError(UnifiedError::FError{Failure.Code == EPackageResourceRegistrationError::ShuttingDown
						? AssetLoadErrors::ShuttingDown : PackageReadErrors::CorruptFile, FormatPackageResourceRegistrationError(Failure)});
				}
				BulkResource = std::move(*Registration);
			}

			if (Options.ExistingPackage) Application.ExistingObjects = Options.ExistingObjects;
			Application.Package = Package;
			Objects.resize(Exports.size(), nullptr);

			auto& Pins = Events.Pins;
			Pins.reserve(Objects.size() + 1);
			Pins.emplace_back(Package);
			if (Application.ExistingObjects)
				for (DObject* Object : *Application.ExistingObjects) Pins.emplace_back(Object);
		}

		{
			FAssetLiveLoadGuard Guard(bScheduled);
			CreateLinkerSkeleton(Application, Events.Pins, Lanes);
			if (Guard.WasRejected()) Application.Load.Fail(FAssetLiveLoadGuard::RejectionError());
		}
		if (Application.Load.IsError()) return std::unexpected(Application.Load.GetError());

		if (LiveLoadGuard.WasRejected()) return std::unexpected(FAssetLiveLoadGuard::RejectionError());
		if (Application.bYielded)
		{
			bFinalized = true;
			return {};
		}
		// Choose sources once for this package; object archives only consume them.
		const FPackageLoadBindings Bindings{
			.BulkResource = std::move(BulkResource),
			.ResolveExternalObject = [ScheduledImports, Policy = Options.DependencyLoadPolicy](const FSoftObjectPath& Path, DObject*& Object)
				-> std::expected<void, UnifiedError::FError> {
				if (ScheduledImports)
				{
					const auto It = ScheduledImports->find(Path);
					if (It == ScheduledImports->end())
						return LinkerApplyError(UnifiedError::FError{AssetLoadErrors::MissingDependency,
							std::format("Missing dependency '{}'.", Path.ToString())});
					Object = It->second;
					return {};
				}
				if (Policy) return Policy->ResolveObject(Path, Object);
				auto Loaded = FAssetRuntimeState::Get().GetLoadService().LoadObjectDetailed(Path, nullptr);
				Object = Loaded.value_or(nullptr);
				if (!Loaded) return std::unexpected(std::move(Loaded.error()));
				return {};
			}};
		{
			FAssetLiveLoadGuard Guard(bScheduled);
			Application.InitializePreload(Options, Bindings);
			if (Guard.WasRejected()) Application.Load.Fail(FAssetLiveLoadGuard::RejectionError());
		}
		if (Application.Load.IsError()) return std::unexpected(Application.Load.GetError());

		if (Options.OnSkeletonReady)
		{
			auto PublishResult = Options.OnSkeletonReady(Package);
			if (!PublishResult)
			{
				return PublishResult;
			}
			bSkeletonPublished = true;
		}

		// Scheduled loads resume only after every peer has an initialized skeleton.
		if (bScheduled)
		{
			OutPackage = Package;
			bFinalized = true;
			return {};
		}

		{
			FScopedObjectLoadPhase DependencyTiming(PackagePath, EObjectLoadPhase::ResolveImports);
			const auto& Dependencies = Options.bCooked ? Application.Linker.Metadata.HardPackageDependencies : Application.LiveDependencies;
			for (const auto& Path : Dependencies)
			{
				DPackage* Dependency = nullptr;
				if (Options.DependencyLoadPolicy)
				{
					if (auto Result = Options.DependencyLoadPolicy->ResolvePackage(Path, Dependency); !Result)
						return LinkerApplyError(std::move(Result.error()));
				}
				else
				{
					auto Loaded = FAssetRuntimeState::Get().GetLoadService().LoadPackageDetailed(Path);
					if (!Loaded) return LinkerApplyError(std::move(Loaded.error()));
					Dependency = *Loaded;
				}
				if (!Dependency)
					return LinkerApplyError(UnifiedError::FError{AssetLoadErrors::MissingDependency, "Dependency resolver returned no package."});
			}

		}

		if (auto Result = PreloadExports(Events); !Result) return Result;
		if (LiveLoadGuard.WasRejected()) return std::unexpected(FAssetLiveLoadGuard::RejectionError());
		if (auto Result = ValidateExports(Events); !Result) return Result;
		if (auto Result = PostLoadExports(Events); !Result) return Result;
		DeferredPostLoadExports(Events);
		if (LiveLoadGuard.WasRejected()) return std::unexpected(FAssetLiveLoadGuard::RejectionError());
		OutPackage = Package;
		bFinalized = true;
		return {};
	}

	auto CreateExports(FLinkerEvents& Events, DPackage*& OutPackage, const FLinkerLoadOptions& Options,
		const FBoundImports& Imports, FExportLanes* Lanes) -> FLinkerResult
	{
		require(OutPackage && OutPackage->IsGraphPrivate()
			&& OutPackage->GetPackagePathIdentity() == Events.Application.Linker.Metadata.PackagePath);
		return ApplyLinker(Events, OutPackage, Options, &Imports, Lanes);
	}

	auto ApplyLivePackageLinker(ObjectPackage::FLinkerTables Linker,
		const FPackagePath& PackagePath, DPackage*& OutPackage, const FLinkerLoadOptions& Options) -> FLinkerResult
	{
		OutPackage = nullptr;
		if (!PackagePath.IsValid())
		{
			return LinkerApplyError(UnifiedError::FError{Durin::AssetLoadErrors::InvalidPath, "Live linker application requires a validated package path."});
		}
		if (Options.bPrivateGraph && Options.ExistingPackage)
			return LinkerApplyError(UnifiedError::FError{Durin::AssetLoadErrors::InvalidObjectGraph, "Private package loading requires a separate candidate."});
		if (Options.bPrivateGraph && (!Options.DependencyLoadPolicy
			|| !Options.DependencyLoadPolicy->bRejectImplicitLiveLoads))
		{
			return LinkerApplyError(UnifiedError::FError{Durin::AssetLoadErrors::InvalidObjectGraph, "Private package loading requires an explicit closed dependency policy."});
		}
		if (Options.DependencyLoadPolicy
			&& (!Options.DependencyLoadPolicy->ResolvePackage
				|| !Options.DependencyLoadPolicy->ResolveObject
				|| !Options.DependencyLoadPolicy->Rollback))
		{
			return LinkerApplyError(UnifiedError::FError{Durin::AssetLoadErrors::InvalidObjectGraph, "An explicit dependency load policy requires package, object, and rollback callbacks."});
		}
		if (Linker.Metadata.PackagePath != PackagePath)
		{
			return LinkerApplyError(UnifiedError::FError{Durin::AssetLoadErrors::InvalidPath, "Linker package identity does not match the requested package path."});
		}
		if (FindPackage(PackagePath.GetView()) != Options.ExistingPackage)
		{
			return LinkerApplyError(UnifiedError::FError{Durin::AssetLoadErrors::AlreadyExists, std::format("A package with the requested path '{}' is already live.", PackagePath.ToString())});
		}
		FLinkerEvents Events;
		if (auto Result = PrepareLinker(Events, std::move(Linker), Options.bCooked); !Result) return Result;
		return ApplyLinker(Events, OutPackage, Options, nullptr);
	}

}

namespace Durin
{
	auto FormatPackageGraphPrepareError(const FPackageGraphPrepareResult& Result) -> std::string
	{
		if (Result) return {};
		if (Result.Cause) return Result.Cause->ToString();
		using R = EPackageGraphPrepareReason;
		switch (Result.Reason)
		{
		case R::Reentrant: return "Package graph preparation cannot be reentered.";
		case R::LoadServiceBusy: return "Package graph preparation requires an idle load service.";
		case R::PackageBudget: return "Package count is outside the preparation budget.";
		case R::RetainedByteBudget: return "Saved batch closures exceed the retained byte budget.";
		case R::Cancelled: return "Package graph preparation cancelled.";
		case R::InvalidSource: return "A validated saved package closure is required.";
		case R::ProjectionFenced: return "Package projection became fenced during preparation.";
		case R::ResidentTargetRequired: return "Scoped dependency loading requires resident replacement targets.";
		case R::DuplicatePackage: return "Duplicate package identity in preparation batch.";
		case R::ObjectBudget: return "Package skeletons exceed the object budget.";
		case R::DependencyProjectionFenced: return "Dependency projection became fenced during preparation.";
		case R::PackageConstruction: return "Could not create private package skeleton.";
		case R::DefaultInnerBudget: return "Default inners exceed the object budget.";
		case R::DependencyIdentityChanged: return "Admitted dependency identity changed during preparation.";
		case R::Allocation: return "Allocation failed during package graph preparation.";
		case R::CallbackException: return "A callback threw during package graph preparation.";
		case R::ClassNotAdmitted: return std::format("Class {} has no isolated deserialization admission.", Result.Subject);
		case R::DependencyNotResident: return std::format("External dependency {} must be admitted and resident before graph preparation.", Result.Subject);
		default: return "Package graph preparation failed.";
		}
	}
}
