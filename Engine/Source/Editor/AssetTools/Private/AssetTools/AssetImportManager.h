#pragma once

#include "CoreMinimal.h"
#include "AssetImportTask.h"
#include "DObject/StrongObjectPtr.h"

namespace Durin::AssetToolsPrivate
{
	class FAssetImportManager
	{
	public:
		using FAccepts = std::function<bool(const FAssetImportInputs&, bool)>;
		using FCreate = std::function<std::expected<std::shared_ptr<IAsyncAssetImportResult>, std::string>(const FAssetImportInputs&)>;

		auto Register(FAccepts Accepts, FCreate Create) -> uint64;
		auto Unregister(uint64 Id) -> void;
		auto SetBrowserSync(std::function<void(std::span<DObject* const>)> Callback) -> void;
		auto ImportAssetAsync(DAssetImportTask& Task) -> std::expected<std::shared_ptr<FImportResult>, std::string>;
		auto SubmitTasks(std::span<const TStrongObjectPtr<DAssetImportTask>> Tasks, bool Scene = false) -> void;
		auto ImportAssets(std::span<const std::string> Files, std::string_view Destination, DFactory* Factory,
			bool Sync, std::vector<std::pair<std::string, std::string>>* Mappings, bool Async, bool Scene) -> std::vector<DObject*>;
		auto CreateWithFactory(std::string_view AssetName, std::string_view Directory, DClass* Class,
			const DFactory* RequestedFactory, FName CallingContext, bool Overwrite, const FAssetImportInputs* Inputs = nullptr) -> DObject*;
		auto Tick() -> void;
		auto Shutdown() -> void;

	private:
		auto SubmitTask(const TStrongObjectPtr<DAssetImportTask>& Owner, bool Scene, bool RequireAsyncAdapter = false)
			-> std::expected<std::shared_ptr<FImportResult>, std::string>;
		auto ForEachActiveImport(auto Visit) -> void;
		auto WaitForCompletion(uint64 Submission, const FImportResult& Run) -> void;
		struct FAdapter
		{
			FAccepts Accepts;
			FCreate Create;
			bool bDispatching = false;
		};
		struct FActiveImport
		{
			uint64 Adapter;
			TStrongObjectPtr<DAssetImportTask> Task;
		};
		std::unordered_set<const DFactory*> ActiveFactories;
		uint64 NextAdapterId = 0;
		std::map<uint64, FAdapter> Adapters;
		uint64 NextSubmission = 0;
		std::map<uint64, FActiveImport> ActiveImports;
		std::function<void(std::span<DObject* const>)> BrowserSync;
	};
}
