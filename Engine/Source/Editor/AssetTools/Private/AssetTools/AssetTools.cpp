#include "AssetTools/AssetToolsModule.h"
#include "AssetTools/AssetRenameManager.h"
#include "ObjectTools.h"
#include "DObject/Archive.h"
#include "DObject/ObjectGraphReplacement.h"

#include "AssetRegistry/Catalog.h"
#include "Asset/Load.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Factories/Factory.h"
#include "AssetImportTask.h"
#include "AssetTools/AssetImportAdapter.h"
#include "AssetTools/AssetImportManager.h"
#include "Misc/CoreDelegates.h"
#include "TickableEditorObject.h"
#include "Editor/EditorEngine.h"
#include "Import/AssetDestinationValidation.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	IMPLEMENT_MODULE(FAssetToolsModule, AssetTools)

	auto DuplicateAssetWithEditorPolicy(std::string_view, std::string_view, DObject*) -> DObject*;
	auto MakeUniqueAssetName(std::string_view, std::string_view, std::string&, std::string&) -> void;


	namespace
	{
		auto Feedback(FFeedbackContext* Warn) -> FFeedbackContext& { return Warn ? *Warn : FFeedbackContext::Get(); }
		auto Reject(FFeedbackContext* Warn, std::string_view Message) -> DObject*
		{
			Feedback(Warn).Error(Message);
			return nullptr;
		}
		auto ValidateClass(DClass* Class) -> bool
		{
			return Class && Class->IsChildOf(DObject::StaticClass()) && !Class->HasAnyClassFlags(EClassFlags::Abstract);
		}

	}

	class FAssetTools final : public IAssetTools, public FTickableEditorObject
	{
	public:
		auto CreateAsset(std::string_view Name, std::string_view Directory, DClass* Class, DFactory* Factory,
			FName CallingContext, bool Overwrite) -> DObject* override
		{
			FPackagePath PackagePath;
			FTopLevelAssetPath Path;
			std::string PackageName(Directory);
			if (!PackageName.ends_with('/')) PackageName += '/';
			if (!FPackagePath::TryCreate(PackageName + std::string(Name), PackagePath)
				|| !FTopLevelAssetPath::TryCreate(PackagePath, Name, Path)) return Reject(nullptr, "The destination identity is invalid.");
			return CreateWithFactory(Path, Class, Factory, {}, nullptr,
				EObjectFlags::Public | EObjectFlags::Standalone | EObjectFlags::Transactional,
				&FFeedbackContext::Get(), CallingContext, Overwrite);
		}
		auto DuplicateAsset(std::string_view Name, std::string_view Directory, DObject* Source) -> DObject* override
		{ return DuplicateAssetWithEditorPolicy(Name, Directory, Source); }
		auto CreateUniqueAssetName(std::string_view Base, std::string_view Suffix, std::string& Package, std::string& Name) -> void override
		{ MakeUniqueAssetName(Base, Suffix, Package, Name); }

		auto GetTickableEditor() const -> DEditorEngine* override { return GEditor; }
		auto Tick(float) noexcept -> void override { GetImportManager().Tick(); }
		auto ImportAssetAsync(DAssetImportTask& Task) -> std::expected<std::shared_ptr<FImportResult>, std::string> override
		{
			return GetImportManager().ImportAssetAsync(Task);
		}
		auto ImportAssetTasks(std::span<DAssetImportTask* const> Tasks) -> void override
		{
			GetImportManager().SubmitTasks(Tasks, ImportWithFactory);
		}
		auto ImportAssets(std::span<const std::string> Files, std::string_view Destination, DFactory* Factory,
			bool Sync, std::vector<std::pair<std::string, std::string>>* Mappings, bool Async, bool Scene) const -> std::vector<DObject*> override
		{
			return GetImportManager().ImportAssets(Files, Destination, Factory, Sync, Mappings, Async, Scene, ImportWithFactory);
		}
		auto RenameAssets(std::span<const FAssetRenameData> Requests) -> bool override
		{ return RenameManager.RenameAssets(Requests); }
		auto OnAssetPostRename() -> TMulticastDelegate<void(std::span<const FAssetRenameData>)>& override { return RenameManager.OnAssetPostRename(); }
		auto FixupReferencers(std::span<DAssetRedirector* const> Objects, bool, ERedirectFixupMode Mode) const -> void override
		{ RenameManager.FixupReferencers(Objects, Mode); }
		auto IsFixupReferencersInProgress() const -> bool override { check(IsInGameThread()); return RenameManager.IsFixing(); }

		static auto GetImportManager() -> AssetToolsPrivate::FAssetImportManager&
		{
			// Provider DLLs can release registrations during static teardown, after AssetTools shutdown.
			static auto* Manager = new AssetToolsPrivate::FAssetImportManager;
			return *Manager;
		}

	private:
		const AssetToolsPrivate::FAssetImportManager::FImportWithFactory ImportWithFactory =
			[this](const FTopLevelAssetPath& Path, DFactory& Factory, const DAssetImportTask& Inputs) {
				return CreateWithFactory(Path, Factory.GetSupportedClass(), &Factory, Inputs.Filename, nullptr,
					EObjectFlags::Public | EObjectFlags::Standalone | EObjectFlags::Transactional,
					&FFeedbackContext::Get(), {}, Inputs.bReplaceExisting, &Inputs);
			};
		AssetToolsPrivate::FAssetRenameManager RenameManager;
		mutable std::unordered_set<DFactory*> ActiveFactories;
		auto CreateWithFactory(const FTopLevelAssetPath& Path, DClass* Class, DFactory* RequestedFactory,
			std::string_view Filename, DObject* Context, EObjectFlags Flags, FFeedbackContext* Warn,
			FName CallingContext = {}, bool Overwrite = false, const DAssetImportTask* ImportTask = nullptr) const -> DObject*
		{
			checkf(IsInGameThread(), "Asset tools creation must run on the game thread.");
			if (!Path.IsValid()) return Reject(Warn, "The destination asset path is invalid.");
			if (!Class && RequestedFactory) Class = RequestedFactory->GetSupportedClass();
			if (!ValidateClass(Class)) return Reject(Warn, "The requested asset class cannot be constructed.");
			const auto* Prototype = RequestedFactory ? RequestedFactory : DFactory::FindFactory(Class);
			if (Prototype && (!Prototype->GetSupportedClass() || !Class->IsChildOf(Prototype->GetSupportedClass())))
				return Reject(Warn, "The selected factory does not support the requested asset class.");
			TStrongObjectPtr<DFactory> Invocation;
			if (Prototype)
			{
				auto* Factory = Prototype->IsClassDefaultObject()
					? Cast<DFactory>(NewObject(Prototype->GetClass(), GetTransientPackage(), NAME_None, EObjectFlags::Transient))
					: RequestedFactory;
				if (!Factory) return Reject(Warn, "The factory invocation could not be created.");
				Invocation = TStrongObjectPtr<DFactory>(Factory);
			}
			if (Invocation && !ActiveFactories.insert(Invocation.Get()).second)
				return Reject(Warn, "The factory is already executing another invocation.");
			struct FFactoryScope
			{
				std::unordered_set<DFactory*>& Active;
				DFactory* Factory;
				~FFactoryScope() { if (Factory) Active.erase(Factory); }
			} FactoryScope{ActiveFactories, Invocation.Get()};
			const auto Destination = InspectAssetDestination(Path.GetPackagePath().GetView());
			if (!Destination && !Destination.AssetExists()) return Reject(Warn, FormatAssetDestinationValidation(Destination));
			std::error_code Error;
			const bool Exists = std::filesystem::exists(Destination.PhysicalPath, Error);
			if (Error == std::errc::not_a_directory) Error.clear(); // The live asset may outlast a temporarily invalid save directory.
			if (Error) return Reject(Warn, "The destination file could not be inspected: " + Error.message());
			DPackage* Current = FindPackage(Path.GetPackagePath().GetView());
			if ((Current || Destination.AssetExists() || Exists) && !Overwrite) return Reject(Warn, "The destination is already occupied.");
			if (Overwrite && !Current && (Destination.AssetExists() || Exists))
			{
				std::optional<UnifiedError::FError> Cause;
				Current = LoadPackage(Path.GetPackagePath(), nullptr, &Cause);
				if (!Current) return Reject(Warn, Cause ? Cause->ToString() : "The existing package could not be loaded.");
			}
			if (Current)
			{
				auto* Existing = Current->FindTopLevelAsset(FName(Path.GetAssetName()));
				if (!Existing || Existing->GetClass() != Class) return Reject(Warn, "Replacement requires an existing asset of the same class.");
			}
			TStrongObjectPtr<DObject> PreviousOwner(Current);
			const bool bWasDirty = Current && Current->IsDirty();
			struct FImportConfiguration
			{
				std::function<void()> Restore;
				~FImportConfiguration() { if (Restore) Restore(); }
			} Configuration;
			if (ImportTask && !Invocation->ConfigureImportTask(*ImportTask,
				Current ? Current->FindTopLevelAsset(FName(Path.GetAssetName())) : nullptr, Warn, Configuration.Restore)) return nullptr;
			auto* Package = CreatePreparedPackage(Path.GetPackagePath());
			if (!Package) return Reject(Warn, "The destination package could not be prepared.");
			const TStrongObjectPtr<DPackage> CandidateOwner(Package);
			auto Abandon = [&] { MarkObjectHierarchyAsGarbage(Package); RequestGarbageCollection(); };
			if (Current)
				for (auto* Sibling : Current->GetTopLevelAssets())
					if (Sibling->GetFName() != FName(Path.GetAssetName()) && !DuplicateObject(Sibling, Package, Sibling->GetFName()))
					{ Abandon(); return Reject(Warn, "A sibling asset could not be preserved."); }
			const FName Name(Path.GetAssetName());
			DObject* Asset = nullptr;
			bool ReportedFailure = false;
			FFeedbackContext FactoryFeedback({}, [&](ELogLevel Level, std::string_view Message) {
				ReportedFailure |= Level >= ELogLevel::Error;
				Feedback(Warn).Serialize(Level, Message);
			});
			if (!Filename.empty())
			{
				bool Canceled = false;
				Asset = Invocation.Get()->FactoryCreateFile(Class, Package, Name, Flags, Filename, {}, &FactoryFeedback, Canceled);
				if (Canceled) Asset = nullptr;
			}
			else if (Invocation.Get()) Asset = Invocation.Get()->FactoryCreateNew(Class, Package, Name, Flags, Context, &FactoryFeedback, CallingContext);
			else Asset = NewObject(Class, Package, Name, Flags);
			if (!Asset) { Abandon(); if (!ReportedFailure) Reject(Warn, "The factory did not create an asset."); return nullptr; }
			if (!Asset || Asset->GetClass() != Class || Asset->GetOuter() != Package || Asset->GetFName() != Name
				|| Package->FindTopLevelAsset(Name) != Asset)
			{ Abandon(); return Reject(Warn, "The factory did not produce the requested registered asset."); }
			if (FindPackage(Path.GetPackagePath().GetView()) != Current || (Current && Current->IsDirty() != bWasDirty))
			{ Abandon(); return Reject(Warn, "The destination changed while the factory was executing."); }
			if (!Overwrite)
			{
				Error.clear();
				const bool Occupied = std::filesystem::exists(Destination.PhysicalPath, Error);
				if (Error == std::errc::not_a_directory) Error.clear();
				if (Occupied || Error) { Abandon(); return Reject(Warn, "The destination file changed while the factory was executing."); }
			}
			PreviousOwner.Reset();
			FObjectGraphReplacement Publication;
			const FObjectReplacementPackagePair Pair{Current, Package};
			auto Applied = Publication.Prepare(std::span{&Pair, 1});
			if (!Applied) { Abandon(); return Reject(Warn, ToString(Applied.error())); }
			Applied = Publication.TryCommit();
			if (!Applied) { Publication.Abort(); return Reject(Warn, ToString(Applied.error())); }
			Package->MarkDirty();
			if (!Current || Current->IsNewlyCreated()) Package->MarkAsNewlyCreated();
			require(Publication.Retire());
			return Asset;
		}

	};

	FAssetImportAdapterRegistration::FAssetImportAdapterRegistration(
		std::function<bool(const DAssetImportTask&, bool)> Accepts,
		std::function<std::expected<std::shared_ptr<IAsyncAssetImportResult>, std::string>(const DAssetImportTask&)> Create)
	{
		Id = FAssetTools::GetImportManager().Register(std::move(Accepts), std::move(Create));
	}
	FAssetImportAdapterRegistration::~FAssetImportAdapterRegistration() { Reset(); }
	auto FAssetImportAdapterRegistration::Reset() -> void
	{
		if (!Id) return;
		FAssetTools::GetImportManager().Unregister(Id);
		Id = 0;
	}

	auto SetAssetImportBrowserSync(std::function<void(std::span<DObject* const>)> Callback) -> void
	{
		FAssetTools::GetImportManager().SetBrowserSync(std::move(Callback));
	}

	auto FAssetToolsModule::StartupModule() -> void
	{
		check(!AssetTools);
		AssetTools = std::make_unique<FAssetTools>();
		auto& Imports = FAssetTools::GetImportManager();
		FCoreDelegates::OnPreExit.AddRaw(&Imports, &AssetToolsPrivate::FAssetImportManager::Shutdown);
	}

	auto FAssetToolsModule::ShutdownModule() -> void
	{
		auto& Imports = FAssetTools::GetImportManager();
		FCoreDelegates::OnPreExit.RemoveAll(&Imports);
		Imports.Shutdown();
		AssetTools.reset();
	}

	auto FAssetToolsModule::Get() -> IAssetTools&
	{
		check(AssetTools);
		return *AssetTools;
	}

	auto IAssetTools::Get() -> IAssetTools&
	{
		return FAssetToolsModule::GetModule().Get();
	}
}
