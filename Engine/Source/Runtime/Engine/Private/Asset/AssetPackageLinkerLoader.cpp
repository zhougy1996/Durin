#include "AssetLoadAuditInternal.h"
#include "Misc/UnifiedError.h"
#include "Asset/LoadErrors.h"
#include "AssetPackageLinker.h"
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
			auto* Object = GDObjectArray.FindObjectWithOuter(Outer, FName(Name), Scope);
			return Object && Object->GetName() == Name ? Object : nullptr;
		}

		struct FExportView
		{
			const ObjectPackage::FPackageExport* Export = nullptr;
			DClass* Class = nullptr;
			std::string Path;
			uint64 OuterId = 0;
			bool bNeedsLoad = true;
			size_t PropertyCount = 0;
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

		auto OutOfTime(const FExportLanes* Lanes) -> bool
		{
			return Lanes && std::chrono::steady_clock::now() >= Lanes->Deadline;
		}

		// The owner keeps the loader, bindings, archive and pin alive until Done.
		// No object pointer or archive is released by a worker task.
		struct FExportWork
		{
			std::unique_ptr<FLoadingObjectEvent> Access;
			// The archive borrows this span through worker completion and owner fallback.
			FExportFields Fields;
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
					Id = Lanes.ExecutionId, Signal = Lanes.Progress] {
					try
					{
						DURIN_PROFILE_CPU_ZONE_NAMED("Asset.WorkerExport");
						DURIN_PROFILE_CPU_ZONE_TEXT(std::format("execution={} export={} op={} type={} {}", Id, Index,
							LexToString(Operation), Type->GetQualifiedName().ToString(), Path.GetView()));
						FAssetLiveLoadGuard Guard;
						if constexpr (Operation == ELoadingOperation::Construct) bRan = Body();
						else bRan = Access->TryRunOnTarget([&](DObject&) { Body(); });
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
			explicit FPackageLinkerLoader(ObjectPackage::FPackageLoadImage&& InImage, FArchiveState Options = {})
				: Image(std::move(InImage)), Linker(Image.Tables), Load(Linker, std::move(Options)) {}
			FPackageLinkerLoader(const FPackageLinkerLoader&) = delete;
			auto operator=(const FPackageLinkerLoader&) -> FPackageLinkerLoader& = delete;
			~FPackageLinkerLoader() { if (Work) Work->Join(); DetachExports(); }

			auto InitializePreload(FPackageLoadBindings InBindings, FExportLanes* Lanes = nullptr) -> void;
			auto DetachExports() -> void;
			auto Preload(DObject* Object) -> void { PreloadPackageObject(Load, Object); }
			auto PreloadExport(size_t Index, FExportLanes* Lanes = nullptr) -> void;
			auto Issue(FExportLanes* Lanes, ELoadingOperation Operation, DClass* Type, DObject* Target) -> bool
			{
				if (!Lanes || !Lanes->Scope || !IsTaskSchedulerRunning()) return false;
				auto Access = Lanes->Scope->TryIssue(Operation, Type, Target);
				if (!Access) return false;
				Work = std::make_unique<FExportWork>();
				Work->Access = std::move(Access);
				return true;
			}
			auto RestoreOverrides(size_t ObjectIndex, std::unique_ptr<FOverriddenPropertyRestoreContext> Restoration) -> void;

			ObjectPackage::FPackageLoadImage Image;
			ObjectPackage::FLinkerTables& Linker;
			FPackageLoadContext Load;
			std::vector<FExportView> Exports;
			FLinkerImports Imports;
			std::vector<DObject*> Objects;
			const std::unordered_set<DObject*>* ExistingObjects = nullptr;
			auto IsExisting(DObject* Object) const -> bool
			{
				return ExistingObjects && ExistingObjects->contains(Object);
			}
			DPackage* Package = nullptr;
			FPackageLoadBindings Bindings;
			std::function<bool()> IsCancelled;
			bool bHasWorld = false;
			std::vector<std::pair<DClass*, FCustomVersionDefinition>> MissingVersions;
			size_t CreateIndex = 0;
			size_t DefaultIndex = 0;
			std::unordered_map<const DObject*, size_t> ExportIndices;
			std::unordered_set<DObject*> NeedsDefaults;
			size_t PreloadIndex = 0;
			bool bYielded = false;
			std::unordered_set<DObject*> Pinned;
			std::unique_ptr<FExportWork> Work;
		};

		// Deprecated ancestors and map keys suppress deprecated evidence, but retain imports.
		enum class EFieldUse { Active, SuppressDeprecated };

		struct FSchemaWalk
		{
			FPackageLoadContext& Load;
			LinkerSchema::FIdentityNormalizer& Identities;
			const std::string& ObjectPath;

			// A route describes a use, not a stored field occurrence. Only restoration records evidence.
			auto Bind(ObjectPackage::FPropertyTag& Tag, DClass* Class, const std::string* FieldPath)
				-> LinkerSchema::FPropertyLoadBinding
			{
				auto* Owner = Identities.NormalizeTag(Tag, FieldPath);
				if (Tag.Type.IsEmpty())
					Load.Fail(UnifiedError::FError{PackageReadErrors::CorruptFile, "Invalid property type after name resolution."});
				else if (Class && !Tag.bNative && (!Owner || !Class->IsChildOf(Owner)))
					Load.Fail(UnifiedError::FError{AssetLoadErrors::UnsupportedProperty,
						std::format("Invalid declaring class {} for field {}.", Tag.DeclaringType, Tag.FieldName)});
				if (Load.IsError()) return {};
				const auto Binding = LinkerSchema::ResolvePropertyForLoad(
					Tag.bNative ? nullptr : Load.Schema.FindOwner(FName(Tag.DeclaringType)), Tag);
				if (Binding.Route == EPropertyLoadRoute::Incompatible
					|| (Binding.Route == EPropertyLoadRoute::Removed && Load.State.bCooking))
					Load.Fail(UnifiedError::FError{AssetLoadErrors::UnsupportedProperty,
						std::format("Serialized field {}::{} is incompatible with the live schema.", Tag.DeclaringType, Tag.FieldName)});
				return Binding;
			}

			auto UsesImport(const ObjectPackage::FExportDependency& Use, DClass* Class) -> bool
			{
				// Cooked dependencies have no field routes. Container steps and native
				// fields cannot be removed by reflected schema evolution.
				const auto& Names = Load.Linker.Names;
				for (const auto& Step : Use.Route)
				{
					if (Step.Kind == ObjectPackage::EUseStep::Reflected)
					{
						ObjectPackage::FPropertyTag Tag{Names[Step.Owner - 1], Names[Step.Name - 1], Step.Type};
						if (Bind(Tag, Class, nullptr).Route == EPropertyLoadRoute::Removed || Load.IsError())
							return false;
					}
					Class = nullptr;
				}
				return true;
			}

			size_t FieldIndex = 0;
			size_t RecordIndex = 0;

			// The index is in wire order. Bind each sibling range before sorting it,
			// preserving stored ordinals for diagnostics even when aliases reorder fields.
			auto PrepareFields(FExportFields& Out, uint32 Count, DClass* Class, EFieldUse Use,
				const std::string& Path) -> void
			{
				const auto& Data = Out.Data;
				const auto Start = Out.Fields.size();
				Out.Fields.resize(Start + Count);
				const bool Audit = Load.Compatibility.Details.has_value();
				ObjectPackage::FPropertyTag Tag;
				for (uint32 Index = 0; Index < Count; ++Index)
				{
					const auto FieldOrdinal = FieldIndex++;
					const auto& Entry = Data.Fields[FieldOrdinal];
					const auto [Provenance, bNative] = Data.FieldFlags(Entry, Class != nullptr);
					const auto FieldPath = Audit ? std::format("{}.properties[{}]", Path, Index) : std::string{};
					auto [It, Added] = Load.Schema.Bindings.try_emplace(
						LinkerSchema::FLoadSchema::FKey{Entry.Owner, Entry.Name, Entry.Type, bNative, Class});
					auto& Bound = It->second;
					if (Added)
					{
						Tag.DeclaringType = Load.Linker.Names[Entry.Owner - 1];
						Tag.FieldName = Load.Linker.Names[Entry.Name - 1];
						Tag.Type = Entry.Type;
						Tag.bNative = bNative;
						const auto Result = Bind(Tag, Class, &FieldPath);
						if (Load.IsError()) return;
						Bound = {std::move(Tag.DeclaringType), std::move(Tag.FieldName), Tag.Type, Result};
					}
					const auto Binding = Bound.Binding;
					auto ChildUse = Use;
					if (Binding.Route == EPropertyLoadRoute::Removed)
					{
						if (!Class) ++Load.Compatibility.DiscardedFieldCount;
						// A removed field owns all records whose parent falls in the
						// discarded prefix. Each record contributes its immediate children.
						while (RecordIndex < Data.Records.size() && Data.Records[RecordIndex].ParentField >= FieldOrdinal
							&& Data.Records[RecordIndex].ParentField < FieldIndex)
							FieldIndex += Data.Records[RecordIndex++].Count;
					}
					else if (Binding.Route == EPropertyLoadRoute::Deprecated && Use == EFieldUse::Active)
					{
						Load.Compatibility.RecordDeprecated(Load.Linker.Metadata.PackagePath, ObjectPath, Bound, Binding.Property->NamePrivate);
						ChildUse = EFieldUse::SuppressDeprecated;
					}
					Out.Fields[Start + Index] = {&Bound, Entry.Offset, Provenance};
					while (RecordIndex < Data.Records.size() && Data.Records[RecordIndex].ParentField == FieldOrdinal)
					{
						const auto& Record = Data.Records[RecordIndex];
						Out.RecordStarts[RecordIndex++] = static_cast<uint32>(Out.Fields.size());
						PrepareFields(Out, Record.Count, nullptr,
							Record.bMapKey ? EFieldUse::SuppressDeprecated : ChildUse, FieldPath);
						if (Load.IsError()) return;
					}
				}
				auto Fields = std::span(Out.Fields).subspan(Start, Count);
				if (!std::ranges::is_sorted(Fields, {}, &FLoadField::Key))
					std::ranges::sort(Fields, {}, &FLoadField::Key);
				if (std::ranges::adjacent_find(Fields, {}, &FLoadField::Key) != Fields.end())
					Load.Fail(UnifiedError::FError{PackageReadErrors::CorruptFile, "Duplicate property identities after name resolution."});
			}
		};

		auto ValidateLinker(FPackageLinkerLoader& Application,
			std::chrono::steady_clock::time_point Deadline = std::chrono::steady_clock::time_point::max()) -> void
		{
			auto& Load = Application.Load;
			if (Load.IsError()) return;
			FScopedObjectLoadPhase Phase(Application.Linker.Metadata.PackagePath, EObjectLoadPhase::ValidateSchema);
			auto& Linker = Application.Linker;
			Application.bYielded = false;
			auto& Exports = Application.Exports;
			if (Exports.empty())
			{
				if (Linker.Metadata.Summary.bCooked != Load.State.bCooking)
					return Load.Fail(UnifiedError::FError{PackageReadErrors::CorruptFile, "Package projection disagrees with load context."});
				std::string VersionError;
				if (!FCustomVersionRegistry::Validate(Load.Versions.CustomVersions, VersionError))
				{
					return Load.Fail(UnifiedError::FError{Durin::PackageReadErrors::UnsupportedVersion, VersionError});
				}
				for (const auto& Definition : FCustomVersionRegistry::GetAll())
				{
					if (Definition.RequiredByClasses.empty()
						|| std::ranges::contains(Load.Versions.CustomVersions, Definition.Guid, &FCustomVersion::Guid)) continue;
					for (const auto& Name : Definition.RequiredByClasses)
						if (auto* RequiredClass = FindClassByQualifiedName(FName(Name)))
							Application.MissingVersions.emplace_back(RequiredClass, Definition);
				}
				Exports.reserve(Linker.Exports.size());
			}
			auto& Report = Application.Load.Compatibility;
			LinkerSchema::FIdentityNormalizer Normalize(Load.Schema, Linker.Metadata.PackagePath,
				Report.CanonicalizedIdentityCount, Report.Details ? &*Report.Details : nullptr);
			while (Exports.size() < Linker.Exports.size())
			{
				const auto Index = Exports.size();
				ObjectPackage::FPackageIndex PackageIndex;
				std::string Path;
				if (!ObjectPackage::FPackageIndex::TryExport(Index, PackageIndex)
					|| !Linker.TryResolvePath(PackageIndex, Path))
					return Load.Fail(UnifiedError::FError{Durin::AssetLoadErrors::InvalidObjectGraph, "An export path cannot be resolved."});
				auto& Export = Linker.Exports[Index];
				uint64 OuterId = 0;
				if (!Export.Outer.IsNull())
				{
					if (!Export.Outer.IsExport() || Export.Outer.GetTableIndex() >= Index)
						return Load.Fail(UnifiedError::FError{Durin::AssetLoadErrors::InvalidObjectGraph, "Export Outer topology is not constructible in table order."}, Path);
					OuterId = static_cast<uint64>(Export.Outer.GetTableIndex() + 1);
				}
				auto& Object = Exports.emplace_back(&Export, nullptr, std::move(Path), OuterId);
				DClass* Class = Object.Class = Normalize.ExportClass(Export.ClassName, Index);
				if (!Class)
				{
					return Load.Fail(UnifiedError::FError{Durin::AssetLoadErrors::UnknownClass, std::format("Serialized class '{}' is unavailable. Enable its required plugin and restart, or restore its native provider, before editing or saving this package.", Object.Export->ClassName)}, Object.Path);
				}
				if (!Object.OuterId && Class->IsChildOf(DWorld::StaticClass()) && std::exchange(Application.bHasWorld, true))
					return Load.Fail(UnifiedError::FError{PackageReadErrors::CorruptFile, "Multiple top-level Worlds."}, Object.Path);
				if (Class->HasAnyClassFlags(EClassFlags::Abstract))
					return Load.Fail(UnifiedError::FError{AssetLoadErrors::InvalidPackageType,
						std::format("Cannot load export of abstract class '{}'. The package must store a concrete export class.",
							Object.Export->ClassName)}, Object.Path);
				for (const auto& [RequiredClass, Version] : Application.MissingVersions)
					if (Class->IsChildOf(RequiredClass))
						return Load.Fail(UnifiedError::FError{Durin::PackageReadErrors::UnsupportedVersion,
							std::format("{} requires custom version '{}' {} at {}; file version is missing.",
								Object.Export->ClassName, Version.Name, Version.Guid.ToString(), Version.CurrentVersion)}, Object.Path);
				Object.PropertyCount = Application.Image.GetPropertyCount(Index);
				FSchemaWalk Schema{Load, Normalize, Object.Path};
				for (const auto& Use : Application.Image.TakeImports(Index))
				{
					if (Schema.UsesImport(Use, Class))
						Application.Imports.insert(Linker.Imports[Use.Target.GetTableIndex()].ObjectPath);
					if (Load.IsError()) return;
				}
				if (Exports.size() < Linker.Exports.size() && std::chrono::steady_clock::now() >= Deadline)
				{
					Application.bYielded = true;
					return;
				}
			}
			Normalize.Finish(Linker);
			if (FObjectLoadTimingSession::IsActive())
			{
				uint64 PropertyCount = 0;
				for (const auto& Export : Exports) PropertyCount += Export.PropertyCount;
				FObjectLoadTimingSession::RecordPackage(Linker.Metadata.PackagePath, Exports.size(), PropertyCount);
			}
			for (const auto& Import : Application.Imports)
			{
				const auto& Dependency = Import.GetPackagePath();
				if (Dependency.GetView().starts_with("/Plugins/") && !FMountPaths::FindMountForVirtualPath(Dependency.GetView()))
					return Load.Fail(UnifiedError::FError{AssetLoadErrors::MissingDependency,
						"Serialized plugin reference '" + Dependency.ToString() + "' has no active mount."});
			}
			if (Application.bHasWorld != EnumHasAnyFlags(Linker.Metadata.Summary.PackageFlags, EPackageFlags::ContainsMap))
				return Load.Fail(UnifiedError::FError{PackageReadErrors::CorruptFile, "World exports disagree with ContainsMap."});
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
			const auto Start = Index;
			Application.bYielded = false;
			for (; Index < Exports.size(); ++Index)
			{
				if (Index != Start && OutOfTime(Lanes)) break;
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

		auto FPackageLinkerLoader::InitializePreload(FPackageLoadBindings InBindings, FExportLanes* Lanes) -> void
		{
			if (GIsGameThreadIdInitialized) CheckGameThread();
			if (Load.IsError()) return;
			const auto& PackagePath = Linker.Metadata.PackagePath;
			if (!Load.State.bCooking)
			{
				FScopedObjectLoadPhase DefaultsTiming(PackagePath, EObjectLoadPhase::InitDefaults, Objects.size());
				if (!DefaultIndex)
				{
					std::vector<DClass*> Classes;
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
				}
				std::vector<size_t> Matched;
				const auto Start = DefaultIndex;
				while (DefaultIndex < Objects.size())
				{
					if (DefaultIndex != Start && OutOfTime(Lanes))
					{
						bYielded = true;
						return;
					}
					auto* Root = Objects[DefaultIndex++];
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
				ExportIndices.clear();
			}
			{
				FScopedObjectLoadPhase VersionsTiming(PackagePath, EObjectLoadPhase::RestoreCustomVersions, Objects.size());
				std::vector<std::pair<FGuid, int32>> LoadedCustomVersions;
				for (const ObjectPackage::FCustomVersion& Version : Load.Versions.CustomVersions)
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
				if (!Exports[Index].bNeedsLoad)
				{
					// Reused exports still participate in compatibility checks but are never overwritten.
					(void)Load.PrepareFields(Image, Index, Exports[Index].Class, Exports[Index].Path);
					if (Load.IsError()) return;
				}
				if (Exports[Index].bNeedsLoad && !Package->IsPreparedAssetPackage())
					Objects[Index]->MarkPendingPostLoad();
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
			if (Work)
			{
				// Explicit owner Preload may reach a peer whose restore is still
				// borrowed. Finish that read before using its archive or values.
				if (!Lanes) Work->Join();
				auto Finished = std::move(Work);
				if (!Finished->Consume(Load) && !Load.IsError()) Load.SerializeValues(*Finished->Read);
				Load.FinishExport(*Finished->Read);
				if (Lanes) return;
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
			auto Fields = Load.PrepareFields(Image, Index, Exports[Index].Class, Exports[Index].Path);
			if (Load.IsError()) return;
			const FPackageOverrideRestore Restore = [this, Index](FPackageLoadContext&, std::unique_ptr<FOverriddenPropertyRestoreContext> Evidence) {
				RestoreOverrides(Index, std::move(Evidence));
			};
			if (Issue(Lanes, ELoadingOperation::Restore, Object->GetClass(), Object))
			{
				Work->Fields = std::move(Fields);
				Work->Read = Load.BeginExport(*Object, Work->Fields, Objects, Bindings,
					Load.State.bCooking ? FPackageOverrideRestore{} : Restore);
				auto* Pending = Work.get();
				Work->Launch<ELoadingOperation::Restore>(*Lanes, Linker.Metadata.PackagePath, Index, Object->GetClass(), [this, Pending] {
					Load.SerializeValues(*Pending->Read);
				});
				bYielded = true;
				return;
			}
			Load.SerializeExport(*Object, Fields, Objects, Bindings,
				Load.State.bCooking ? FPackageOverrideRestore{} : Restore);
		}

		auto FPackageLinkerLoader::RestoreOverrides(size_t ObjectIndex, std::unique_ptr<FOverriddenPropertyRestoreContext> Restoration) -> void
		{
			const auto& PackagePath = Linker.Metadata.PackagePath;
			const auto& Export = Exports[ObjectIndex];
			if (IsCancelled && IsCancelled())
				return Load.Fail(UnifiedError::FError{AssetLoadErrors::Cancelled, "Package graph preparation cancelled."}, Export.Path);
			FScopedObjectLoadPhase EditorTiming(PackagePath, EObjectLoadPhase::RestoreEditorState, 1, Export.PropertyCount);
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
				for (const auto& Export : Loader.Exports) PropertyCount += Export.PropertyCount;
			FScopedObjectLoadPhase Phase(Loader.Linker.Metadata.PackagePath, EObjectLoadPhase::Preload, Loader.Objects.size(), PropertyCount);
			auto& Index = Loader.PreloadIndex;
			const auto Start = Index;
			Loader.bYielded = false;
			for (; Index < Loader.Objects.size(); ++Index)
			{
				if (Index != Start && OutOfTime(Lanes)) break;
				Loader.PreloadExport(Index, Lanes);
				if (Loader.bYielded || Loader.Load.IsError()) return;
			}
			Loader.bYielded = Index != Loader.Objects.size();
		}

	}

	FLinkerCompatibilityEvidence::FLinkerCompatibilityEvidence()
	{
		if (GetActiveAssetLoadAudit()) Details.emplace();
	}
	auto FLinkerCompatibilityEvidence::RecordDeprecated(const FPackagePath& Package, const std::string& ObjectPath,
		const LinkerSchema::FBoundTag& Tag, FName Property) -> void
	{
		++DeprecatedFieldRouteCount;
		if (Details) Details->DeprecatedRouteEvidence.push_back({
			.PackagePath = Package, .ObjectPath = ObjectPath,
			.DeclaringType = Tag.DeclaringType, .StoredFieldName = Tag.FieldName,
			.DeprecatedPropertyName = Property.ToString()});
	}

	auto FLinkerCompatibilityEvidence::TransferAudit() -> void
	{
		if (auto* Audit = GetActiveAssetLoadAudit(); Audit && Details)
		{
			std::ranges::sort(Details->CanonicalizationEvidence, [](const auto& Left, const auto& Right) {
				return std::tie(Left.Location, Left.LogicalPath, Left.Kind, Left.StoredIdentity, Left.CurrentIdentity)
					< std::tie(Right.Location, Right.LogicalPath, Right.Kind, Right.StoredIdentity, Right.CurrentIdentity);
			});
			Audit->CanonicalizationEvidence.insert(Audit->CanonicalizationEvidence.end(),
				std::make_move_iterator(Details->CanonicalizationEvidence.begin()),
				std::make_move_iterator(Details->CanonicalizationEvidence.end()));
			Audit->DeprecatedRouteEvidence.insert(Audit->DeprecatedRouteEvidence.end(),
				std::make_move_iterator(Details->DeprecatedRouteEvidence.begin()),
				std::make_move_iterator(Details->DeprecatedRouteEvidence.end()));
		}
	}

	auto FPackageLoadContext::PrepareFields(ObjectPackage::FPackageLoadImage& Image, size_t Index,
		DClass* Class, const std::string& Path) -> FExportFields
	{
		FExportFields Fields;
		if (IsError()) return Fields;
		Fields.Data = Image.TakeExport(Index);
		Fields.Fields.reserve(Fields.Data.Fields.size());
		Fields.RecordStarts.resize(Fields.Data.Records.size());
		LinkerSchema::FIdentityNormalizer Normalize(Schema, Linker.Metadata.PackagePath,
			Compatibility.CanonicalizedIdentityCount, Compatibility.Details ? &*Compatibility.Details : nullptr);
		FSchemaWalk{*this, Normalize, Path}.PrepareFields(Fields, Fields.Data.PropertyCount, Class,
			EFieldUse::Active, Compatibility.Details ? std::format("objects[{}]", Index) : std::string{});
		// Only the ordered bindings and record extents are needed by the archive.
		std::vector<ObjectPackage::FExportData::FField>{}.swap(Fields.Data.Fields);
		return Fields;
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
			FAssetLiveLoadGuard Guard;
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
			std::deque<FPackageLinkerLoader> Applications;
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
				ObjectPackage::FPackageLoadImage InImage;
				ObjectPackage::FPackageReaderResult ReaderDiagnostic;
				const auto& Bulk = Source.Storage.GetBulkResource();
				if (!(ReaderDiagnostic = InImage.Read(Source.Storage.GetMainBytes(),
					Bulk ? Bulk->GetSegmentExtent() : 0, CurrentPath)))
					return {.Status = S::InvalidClosure, .PackagePath = CurrentPath, .Reason = R::Reader, .Cause = UnifiedError::FError{ReaderDiagnostic.Reason == ObjectPackage::EPackageReaderReason::UnsupportedVersion
						? PackageReadErrors::UnsupportedVersion : PackageReadErrors::CorruptFile, ObjectPackage::FormatPackageError(ReaderDiagnostic)}};
				auto& Application = Applications.emplace_back(std::move(InImage));
				ValidateLinker(Application);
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
				for (const auto& Import : Application.Imports)
				{
					const auto& Path = Import.GetPackagePath();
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
			FAssetLiveLoadGuard LiveLoadGuard;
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
				Application.InitializePreload(Bindings);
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
					|| Application.Load.Compatibility.CanonicalizedIdentityCount != 0
					|| Application.Load.Compatibility.DeprecatedFieldRouteCount != 0 || Application.Load.Compatibility.DiscardedFieldCount != 0);
				Application.Load.Compatibility.TransferAudit();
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
		FLinkerEvents(ObjectPackage::FPackageLoadImage&& InImage, FArchiveState Options)
			: Application(std::move(InImage), std::move(Options)) {}

		// Keep exports pinned until the loader has joined any outstanding task.
		std::vector<TStrongObjectPtr<DObject>> Pins;
		FPackageLinkerLoader Application;
		size_t ValidationIndex = 0;
		size_t PostLoadIndex = 0;
		size_t DeferredIndex = 0;
		FPackageExportSnapshot DiskExports;
		FXxHash128 MainDigest{};
	};

	auto HasPendingExports(const FLinkerEvents& Events) -> bool { return Events.Application.bYielded; }
	auto CanAdvanceExports(const FLinkerEvents& Events) -> bool
	{
		return !Events.Application.Work || Events.Application.Work->Done.IsTriggered();
	}

	auto PrepareLinker(ObjectPackage::FPackageLoadImage&& InImage, FArchiveState Options) -> std::shared_ptr<FLinkerEvents>
	{
		return std::make_shared<FLinkerEvents>(std::move(InImage), std::move(Options));
	}

	auto ValidateSummary(FLinkerEvents& Events, FLinkerImports& Imports,
		std::chrono::steady_clock::time_point Deadline) -> FLinkerResult
	{
		auto& Application = Events.Application;
		ValidateLinker(Application, Deadline);
		if (Application.Load.IsError()) return std::unexpected(Application.Load.GetError());
		if (!Application.bYielded) Imports = std::move(Application.Imports);
		return {};
	}

	auto PreloadExports(FLinkerEvents& Events, FExportLanes* Lanes) -> FLinkerResult
	{
		auto& Application = Events.Application;
		FAssetLiveLoadGuard Guard;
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
		const FObjectGraphLoadContext Context{.bCooked = Events.Application.Load.State.bCooking};
		FScopedObjectLoadPhase Timing(Loader.Linker.Metadata.PackagePath,
			EObjectLoadPhase::ValidateLoadedGraph, Events.ValidationIndex == 0 && !Loader.Work ? Loader.Objects.size() : 0);
		FAssetLiveLoadGuard Guard;
		Loader.bYielded = false;
		auto& Index = Events.ValidationIndex;
		const auto Start = Index;
		for (; Index < Loader.Objects.size(); ++Index)
		{
			if (Index != Start && OutOfTime(Lanes))
			{
				Loader.bYielded = true;
				return {};
			}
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
		const bool bRestoring = Application.ExistingObjects != nullptr;
#if DURIN_WITH_EDITORONLY_DATA
		auto& Thumbnails = Application.Linker.Thumbnails;
		if (!bRestoring)
			Package->SetThumbnailMap(Thumbnails.empty() ? nullptr : std::make_unique<FThumbnailMap>(std::move(Thumbnails)));
#endif
		Events.DiskExports = FPackageExportSnapshot(Objects);
		if (!bRestoring) Package->ClearDirty();
	}

	auto PostLoadExports(FLinkerEvents& Events, FExportLanes* Lanes) -> FLinkerResult
	{
		auto& Loader = Events.Application;
		auto& Index = Events.PostLoadIndex;
		if (!Index) BeginPostLoad(Events);
		Loader.bYielded = false;
		if (!Lanes || !Lanes->Scope) return {};
		if (auto Finished = std::move(Loader.Work))
		{
			Finished->Consume(Loader.Load);
			if (Loader.Load.IsError()) return std::unexpected(Loader.Load.GetError());
		}
		// Advance before dispatch. If GC declines the borrow, the object's
		// pending bit still admits it to the owner pass without resubmission.
		const auto Start = Index;
		while (Index < Loader.Objects.size())
		{
			if (Index != Start && OutOfTime(Lanes))
			{
				Loader.bYielded = true;
				break;
			}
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

	auto DeferredPostLoadExports(FLinkerEvents& Events, std::chrono::steady_clock::time_point Deadline) -> void
	{
		auto& Application = Events.Application;
		FScopedObjectLoadPhase Timing(Application.Linker.Metadata.PackagePath, EObjectLoadPhase::PostLoad, Application.Objects.size());
		auto& Index = Events.DeferredIndex;
		Application.bYielded = false;
		while (Index < Application.Objects.size())
		{
			Application.Objects[Application.Objects.size() - ++Index]->ConditionalPostLoad();
			if (Index < Application.Objects.size() && std::chrono::steady_clock::now() >= Deadline)
			{
				Application.bYielded = true;
				return;
			}
		}
		Application.Load.Compatibility.TransferAudit();
	}

	auto CommitExports(FLinkerEvents& Events) -> std::vector<TStrongObjectPtr<DObject>>
	{
		auto& Application = Events.Application;
		auto* Package = Application.Package;
		Package->RecordDiskExports(std::move(Events.DiskExports), Events.MainDigest, Application.Linker.Metadata.Summary.PackageFlags);
		const auto& Report = Application.Load.Compatibility;
		Package->SetCanonicalResaveRecommended(Package->IsCanonicalResaveRecommended()
			|| Report.CanonicalizedIdentityCount != 0
			|| Report.DeprecatedFieldRouteCount != 0 || Report.DiscardedFieldCount != 0);
		return std::move(Events.Pins);
	}

	auto CreateExports(FLinkerEvents& Events, const FExportDestination& Destination,
		const FBoundImports& Imports, FExportLanes* Lanes) -> FLinkerResult
	{
		auto& Application = Events.Application;
		const auto& Path = Application.Linker.Metadata.PackagePath;
		require(Destination.Package.IsGraphPrivate() && Destination.Package.GetPackagePathIdentity() == Path);
		if (!Application.Package)
		{
			Application.Bindings.BulkResource = Destination.BulkResource;
			Events.MainDigest = Destination.MainDigest;
			Application.Package = &Destination.Package;
			Application.ExistingObjects = Destination.ExistingObjects;
			Application.Objects.resize(Application.Exports.size(), nullptr);
			Events.Pins.reserve(Application.Objects.size() + 1);
			Events.Pins.emplace_back(Application.Package);
		}

		FAssetLiveLoadGuard Guard;
		CreateLinkerSkeleton(Application, Events.Pins, Lanes);
		if (Guard.WasRejected()) Application.Load.Fail(FAssetLiveLoadGuard::RejectionError());
		if (Application.Load.IsError()) return std::unexpected(Application.Load.GetError());
		if (Application.bYielded) return {};

		// Binding fills this map before any serializer can follow an import.
		Application.InitializePreload({Application.Bindings.BulkResource,
			[&Imports](const FSoftObjectPath& Path, DObject*& Object) -> FLinkerResult {
				const auto It = Imports.find(Path);
				if (It == Imports.end())
					return LinkerApplyError(UnifiedError::FError{AssetLoadErrors::MissingDependency,
						std::format("Missing dependency '{}'.", Path.ToString())});
				Object = It->second;
				return {};
			}}, Lanes);
		if (Guard.WasRejected()) Application.Load.Fail(FAssetLiveLoadGuard::RejectionError());
		if (Application.Load.IsError()) return std::unexpected(Application.Load.GetError());
		return {};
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
