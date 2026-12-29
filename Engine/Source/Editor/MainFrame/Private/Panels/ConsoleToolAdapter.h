#pragma once

#include "CoreMinimal.h"
#include "Console/ConsoleCommand.h"
#include "Tools/EditorToolSubsystem.h"
#include "DObject/WeakObjectPtr.h"

namespace Durin::MainFrame
{
	// GameThread adapter. Legacy text stays in its parser; tool text uses schema-directed conversion.
	class FConsoleToolAdapter final
	{
	public:
		FConsoleToolAdapter(DEditorEngine& Editor, std::function<void()> ClearConsole,
			FConsoleCommandRegistry& Legacy = FConsoleCommandRegistry::Get());
		~FConsoleToolAdapter();
		FConsoleToolAdapter(const FConsoleToolAdapter&) = delete;
		auto operator=(const FConsoleToolAdapter&) -> FConsoleToolAdapter& = delete;
		auto Execute(std::string_view Line) -> FConsoleCommandResult;
		auto FindCompletions(std::string_view Prefix) -> std::vector<std::string>;
		auto Poll() -> std::vector<FConsoleCommandResult>;
	private:
		auto ListHelp() -> FConsoleCommandResult;
		auto ExecuteInternal(std::string_view Line) -> FConsoleCommandResult;
		auto ResolveSubsystem() const -> DEditorToolSubsystem*;
		TWeakObjectPtr<DEditorEngine> Host;
		std::function<void()> ClearConsole;
		FConsoleCommandRegistry& Legacy;
		std::shared_ptr<FEditorToolService> Endpoint;
		std::vector<FEditorToolInvocationId> Pending;
	};
}
