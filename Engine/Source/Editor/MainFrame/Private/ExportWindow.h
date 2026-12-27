#pragma once

#include "CoreMinimal.h"
#include "GameExport.h"

namespace Durin { class MWidget; }

namespace Durin::MainFrame
{
	class FExportWindow final
	{
	public:
		using FWorker = std::function<decltype(RunGameExportWorker)>;
		explicit FExportWindow(FWorker InWorker = RunGameExportWorker) : RunWorker(std::move(InWorker)) {}
		~FExportWindow();
		auto Open() -> std::shared_ptr<MWidget>;
		auto Close() -> void;
		auto Tick(std::string_view ProjectFile, const std::function<bool()>& SaveAll) -> void;
		auto Stop() -> void;

	private:
		struct FView;
		std::shared_ptr<FView> View;
		struct FOptions
		{
			std::string Project;
			std::string Output;
			size_t Configuration = 1;
			bool Verify = false;
			bool Archive = false;
		} Options;

		auto Start(bool Preview) -> void;
		auto Run(const FOptions& Job, bool Preview, std::stop_token StopToken) -> void;
		FWorker RunWorker;
		std::jthread Worker;
		std::mutex Mutex;
		std::string Progress;
		std::optional<std::string> Result;
		std::string Status = "Ready";
		std::string Message;
	};
}
