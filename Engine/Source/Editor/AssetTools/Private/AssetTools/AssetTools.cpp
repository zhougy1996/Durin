#include "AssetTools/AssetToolsModule.h"
#include "AssetTools/AssetRenameManager.h"
#include "AssetTools/AssetImportAdapter.h"
#include "AssetTools/AssetImportManager.h"
#include "DObject/StrongObjectPtr.h"
#include "Misc/CoreDelegates.h"
#include "TickableEditorObject.h"
#include "Editor/EditorEngine.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	IMPLEMENT_MODULE(FAssetToolsModule, AssetTools)

	auto DuplicateAssetWithEditorPolicy(std::string_view, std::string_view, DObject*) -> DObject*;
	auto MakeUniqueAssetName(std::string_view, std::string_view, std::string&, std::string&) -> void;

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
		std::function<std::expected<std::shared_ptr<IAsyncAssetImportResult>, std::string>(const FAssetImportInputs&)> Create)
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
