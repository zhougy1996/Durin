#include "AssetTools/AssetToolsModule.h"
#include "AssetTools/AssetRenameManager.h"
#include "AssetTools/AssetImportAdapter.h"
#include "AssetTools/AssetImportManager.h"
#include "Asset/Load.h"
#include "Asset/Redirector.h"
#include "AssetRegistry/Catalog.h"
#include "Console/ConsoleCommand.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Misc/FeedbackContext.h"
#include "Misc/CoreDelegates.h"
#include "TickableEditorObject.h"
#include "Editor/EditorEngine.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	IMPLEMENT_MODULE(FAssetToolsModule, AssetTools)

	auto DuplicateAssetWithEditorPolicy(std::string_view, std::string_view, DObject*) -> DObject*;
	auto MakeUniqueAssetName(std::string_view, std::string_view, std::string&, std::string&) -> void;

	namespace
	{
		auto FixupProjectRedirectors(std::span<const std::string> Args) -> FConsoleCommandResult
		{
			if (Args.size() > 1 || (!Args.empty() && Args[0] != "rewrite-only" && Args[0] != "rewrite-and-delete"))
				return FConsoleCommandResult::Failure("Usage: asset.fixup_redirectors [rewrite-only|rewrite-and-delete]");
			if (!IsInGameThread() || !GEditor || !GEditor->GetTransactor())
				return FConsoleCommandResult::Failure("Redirector fix-up requires an editor transactor on the game thread.");

			std::vector<FPackagePath> Paths;
			for (const auto& [Path, Data] : CaptureAssetCatalogSnapshot().Assets)
				if (std::ranges::any_of(Data.TopLevelAssets, &FAssetData::IsRedirector)) Paths.push_back(Path);
			std::ranges::sort(Paths, {}, &FPackagePath::GetView);

			std::string Errors;
			auto& Parent = FFeedbackContext::Get();
			FFeedbackContext Feedback({}, [&](ELogLevel Level, std::string_view Message) {
				if (Level < ELogLevel::Error) return Parent.Serialize(Level, Message);
				if (!Errors.empty()) Errors += '\n';
				Errors += Message;
			});
			FScopedFeedbackContext Scope(Feedback);
			std::vector<DAssetRedirector*> Redirectors;
			for (const auto& Path : Paths)
			{
				auto* Package = LoadPackage(Path);
				if (!Package)
				{
					Feedback.Error(std::format("Could not load {} for redirector fix-up.", Path.GetView()));
					continue;
				}
				for (auto* Asset : Package->GetTopLevelAssets())
					if (auto* Alias = Cast<DAssetRedirector>(Asset)) Redirectors.push_back(Alias);
			}
			const auto Mode = !Args.empty() && Args[0] == "rewrite-only"
				? ERedirectFixupMode::LeaveFixedUpRedirectors : ERedirectFixupMode::DeleteFixedUpRedirectors;
			IAssetTools::Get().FixupReferencers(Redirectors, true, Mode);
			if (!Errors.empty()) return FConsoleCommandResult::Failure(std::move(Errors));
			return FConsoleCommandResult::Success("Redirector fix-up complete.");
		}
	}

	class FAssetTools final : public IAssetTools, public FTickableEditorObject
	{
	public:
		auto CreateAsset(std::string_view Name, std::string_view Directory, DClass* Class, const DFactory* Factory,
			FName CallingContext, bool Overwrite) -> DObject* override
		{
			return GetImportManager().CreateWithFactory(Name, Directory, Class, Factory, CallingContext, Overwrite);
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
			// Pin the entire selection before callbacks can edit the caller's array.
			const std::vector<TStrongObjectPtr<DAssetImportTask>> Owners(Tasks.begin(), Tasks.end());
			GetImportManager().SubmitTasks(Owners);
		}
		auto ImportAssets(std::span<const std::string> Files, std::string_view Destination, DFactory* Factory,
			bool Sync, std::vector<std::pair<std::string, std::string>>* Mappings, bool Async, bool Scene) const -> std::vector<DObject*> override
		{
			return GetImportManager().ImportAssets(Files, Destination, Factory, Sync, Mappings, Async, Scene);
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
		AssetToolsPrivate::FAssetRenameManager RenameManager;
	};

	FAssetImportAdapterRegistration::FAssetImportAdapterRegistration(
		std::function<bool(const FAssetImportInputs&, bool)> Accepts,
		std::function<std::expected<std::unique_ptr<IAssetImportOperation>, std::string>(const FAssetImportInputs&)> Create)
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
		FixupCommand = FConsoleCommandRegistry::Get().RegisterCommand({
			"asset.fixup_redirectors", "Fixes every project redirector without source-control automation.",
			"asset.fixup_redirectors [rewrite-only|rewrite-and-delete]", FixupProjectRedirectors});
	}

	auto FAssetToolsModule::ShutdownModule() -> void
	{
		FConsoleCommandRegistry::Get().UnregisterCommand(FixupCommand);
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
