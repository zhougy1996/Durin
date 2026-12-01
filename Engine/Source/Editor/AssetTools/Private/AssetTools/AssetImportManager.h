#pragma once

#include "CoreMinimal.h"
#include "AssetImportTask.h"
#include "DObject/StrongObjectPtr.h"

namespace Durin
{
	class FTopLevelAssetPath;
}

namespace Durin::AssetToolsPrivate
{
	class FAssetImportManager
	{
	public:
		using FAccepts = std::function<bool(const DAssetImportTask&, bool)>;
		using FCreate = std::function<std::expected<std::shared_ptr<IAsyncAssetImportResult>, std::string>(const DAssetImportTask&)>;
		using FImportWithFactory = std::function<DObject*(const FTopLevelAssetPath&, DFactory&, const DAssetImportTask&)>;

		auto Register(FAccepts Accepts, FCreate Create) -> uint64;
		auto Unregister(uint64 Id) -> void;
		auto SetBrowserSync(std::function<void(std::span<DObject* const>)> Callback) -> void;
		auto ImportAssetAsync(DAssetImportTask& Task) -> std::expected<std::shared_ptr<FImportResult>, std::string>;
		auto SubmitTasks(std::span<DAssetImportTask* const> Tasks, const FImportWithFactory& ImportWithFactory,
			bool Scene = false) -> void;
		auto ImportAssets(std::span<const std::string> Files, std::string_view Destination, DFactory* Factory,
			bool Sync, std::vector<std::pair<std::string, std::string>>* Mappings, bool Async, bool Scene,
			const FImportWithFactory& ImportWithFactory) -> std::vector<DObject*>;
		auto Tick() -> void;
		auto Shutdown() -> void;

	private:
		auto SubmitTask(const TStrongObjectPtr<DAssetImportTask>& Owner, const FImportWithFactory* FactoryFallback, bool Scene)
			-> std::expected<std::shared_ptr<FImportResult>, std::string>;
		static auto WaitForCompletion(DAssetImportTask& Task, const FImportResult& Run) -> void;
		struct FAdapter
		{
			uint64 Id;
			FAccepts Accepts;
			FCreate Create;
			size_t Dispatches = 0;
		};
		struct FActiveImport
		{
			uint64 Adapter;
			TStrongObjectPtr<DAssetImportTask> Task;
			TStrongObjectPtr<DAssetImportTask> Inputs;
			std::shared_ptr<FImportResult> Run;
		};
		uint64 NextAdapterId = 0;
		std::vector<std::shared_ptr<FAdapter>> Adapters;
		std::vector<FActiveImport> ActiveImports;
		std::function<void(std::span<DObject* const>)> BrowserSync;
	};
}
