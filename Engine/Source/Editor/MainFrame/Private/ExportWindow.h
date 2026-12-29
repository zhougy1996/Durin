#pragma once

#include "CoreMinimal.h"
#include "TickableEditorObject.h"

namespace Durin { class MWidget; }

namespace Durin::MainFrame
{
	class FExportWindow final : public FTickableEditorObject
	{
	public:
		FExportWindow(DEditorEngine& InEditor, std::function<bool()> InCanSave, std::function<bool()> InSaveAll)
			: Editor(InEditor), CanSave(std::move(InCanSave)), SaveAll(std::move(InSaveAll)) {}
		~FExportWindow() override;
		auto Open() -> std::shared_ptr<MWidget>;
		auto Close() -> void;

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

		auto SetMessage(std::string Text) -> void;
		auto Start(bool Preview) -> void;
		auto Run(const FOptions& Job, bool Preview, std::stop_token StopToken) -> void;
		auto GetTickableEditor() const -> DEditorEngine* override { return &Editor; }
		auto IsTickable() const -> bool override { return Worker.joinable(); }
		auto Tick(float) noexcept -> void override;
		DEditorEngine& Editor;
		std::function<bool()> CanSave, SaveAll;
		std::jthread Worker;
		std::mutex Mutex;
		std::optional<std::string> Progress;
		std::optional<std::string> Result;
		std::string Status = "Ready";
		std::string Message;
	};
}
