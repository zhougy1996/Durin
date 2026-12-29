#include "Panels/ConsoleToolAdapter.h"
#include "Panels/ConsoleToolArguments.h"
#include "Editor/EditorEngine.h"
#include "Misc/StringHelper.h"
#include "Threading/RunnableThread.h"

namespace Durin::MainFrame
{
	namespace
	{
		// Match legacy command-name escaping without touching the argument text.
		auto CommandName(std::string_view Line) -> std::string
		{
			std::string Name;
			char Quote = 0;
			bool Escaped = false, Started = false;
			for (char C : Line)
			{
				if (Escaped) { Name += C; Escaped = false; Started = true; }
				else if (C == '\\') { Escaped = true; Started = true; }
				else if (Quote) { if (C == Quote) Quote = 0; else Name += C; }
				else if (C == '\'' || C == '"') { Quote = C; Started = true; }
				else if (std::isspace(static_cast<unsigned char>(C))) { if (Started) break; }
				else { Name += C; Started = true; }
			}
			return Name;
		}

		constexpr std::string_view ClearDescription = "Clears the editor console.";

		auto ToolUsage(const std::string& Name, const FToolDescriptor& Tool) -> std::string
		{
			std::string Usage = Name;
			for (const auto& [Field, Schema] : Tool.Input.Properties)
				if (Field != "args-file" && Schema.Type != EToolValueType::Object && Schema.Type != EToolValueType::Array)
				{
					Usage += " --" + Field + " <";
					Usage += Schema.Type == EToolValueType::Boolean ? "true|false" : Schema.Type == EToolValueType::String ? "string" : "scalar";
					if (Schema.Type == EToolValueType::String && !Schema.Enum.empty())
					{
						Usage += ":";
						for (const auto& Value : Schema.Enum)
							if (const auto* Text = std::get_if<std::string>(&Value.Data)) Usage += *Text + "|";
						if (Usage.back() == '|') Usage.pop_back();
					}
					Usage += Schema.Default ? "> (default)" : ">";
				}
			Usage += "\n   or: " + Name + " --args-file <path>";
			return Usage;
		}

		auto ReceiptName(FEditorToolInvocationId Id) -> std::string { return std::format("{}:{}", Id.Session, Id.Sequence); }
	}
	FConsoleToolAdapter::FConsoleToolAdapter(DEditorEngine& Editor, std::function<void()> InClearConsole,
		FConsoleCommandRegistry& InLegacy)
		: Host(&Editor), ClearConsole(std::move(InClearConsole)), Legacy(InLegacy)
	{
		require(IsInGameThread());
		if (auto* Tools = ResolveSubsystem()) Endpoint = Tools->GetService();
	}
	FConsoleToolAdapter::~FConsoleToolAdapter()
	{
		if (Endpoint) for (const auto& Item : Pending) (void)Endpoint->Cancel(Item);
	}
	auto FConsoleToolAdapter::ResolveSubsystem() const -> DEditorToolSubsystem*
	{
		auto* Editor = Host.Get();
		return Editor ? Editor->GetEditorSubsystem<DEditorToolSubsystem>() : nullptr;
	}
	auto FConsoleToolAdapter::ListHelp() -> FConsoleCommandResult
	{
		std::map<std::string, std::string> Lines;
		auto Add = [&](const std::string& Name, std::string_view Description) {
			auto [It, Inserted] = Lines.try_emplace(StringUtils::FoldAscii(Name));
			It->second = Inserted ? std::format("{}: {}", Name, Description) : Name + " [COLLISION]";
		};
		Add("clear", ClearDescription);
		for (const auto& Command : Legacy.GetCommands()) Add(Command.Name, Command.Description);
		if (auto* Tools = ResolveSubsystem())
		{
			const auto Catalog = Tools->ListToolsets();
			for (const auto& Set : Catalog.Toolsets)
				for (const auto& Tool : Set.Descriptor.Tools)
					Add(Set.Descriptor.Name + "/" + Tool.Name, Tool.Description);
		}
		std::string Text = "Available commands:";
		for (const auto& [Key, Line] : Lines) Text += "\n" + Line;
		return FConsoleCommandResult::Success(std::move(Text));
	}

	auto FConsoleToolAdapter::FindCompletions(std::string_view Prefix) -> std::vector<std::string>
	{
		require(IsInGameThread());
		const auto Key = StringUtils::FoldAscii(Prefix);
		auto Matches = Legacy.FindCompletions(Key);
		std::unordered_set<std::string> LegacyNames;
		for (const auto& Name : Matches) LegacyNames.insert(StringUtils::FoldAscii(Name));
		auto Add = [&](std::string Name) {
			if (Name.starts_with(Key) && !LegacyNames.contains(Name)) Matches.push_back(std::move(Name));
		};
		Add("clear");
		if (auto* Tools = ResolveSubsystem())
			for (const auto& Address : Tools->ListToolAddresses())
				Add(Address.Toolset + "/" + Address.Tool);
		return Matches;
	}

	auto FConsoleToolAdapter::Execute(std::string_view Line) -> FConsoleCommandResult
	{
		try { return ExecuteInternal(Line); }
		catch (const std::exception& Error) { return FConsoleCommandResult::Failure(std::string("Console dispatch failed: ") + std::string(Error.what()).substr(0, 4096)); }
		catch (...) { return FConsoleCommandResult::Failure("Console dispatch failed with an unknown error."); }
	}
	auto FConsoleToolAdapter::ExecuteInternal(std::string_view Line) -> FConsoleCommandResult
	{
		if (!IsInGameThread()) return FConsoleCommandResult::Failure("Console dispatch requires GameThread.");
		if (Line.size() > MaxConsoleToolTextBytes) return FConsoleCommandResult::Failure("Command text exceeds 1 MiB.");
		auto Key = StringUtils::FoldAscii(CommandName(Line));
		const bool Help = Key == "help";
		if (Help)
		{
			auto Tokens = TokenizeToolText(Line);
			if (!Tokens) return FConsoleCommandResult::Failure(Tokens.error());
			if (Tokens->size() == 1) return ListHelp();
			if (Tokens->size() != 2) return FConsoleCommandResult::Failure("Usage: help [command]");
			Key = StringUtils::FoldAscii(Tokens->back());
		}

		auto Collision = [&] {
			return Help ? FConsoleCommandResult::Success(Key + " [COLLISION]")
				: FConsoleCommandResult::Failure("Command name collision: " + Key);
		};
		if (Key == "clear")
		{
			if (Legacy.FindCommand(Key)) return Collision();
			if (Help) return FConsoleCommandResult::Success(std::format("clear: {}\nUsage: clear", ClearDescription));
			auto Tokens = TokenizeToolText(Line);
			if (!Tokens || Tokens->size() != 1) return FConsoleCommandResult::Failure("Usage: clear");
			ClearConsole();
			return FConsoleCommandResult::Success();
		}

		// Tool addresses are lowercase. Leave legacy spelling and argument escapes intact.
		const auto Slash = Key.find('/');
		if (Slash == Key.npos) return Legacy.Execute(Line);
		auto* Tools = ResolveSubsystem();
		if (!Tools) return Legacy.Execute(Line);
		FToolAddress Address{Key.substr(0, Slash), Key.substr(Slash + 1)};
		const auto Tool = Tools->DescribeTool(Address);
		if (!Tool) return Legacy.Execute(Line);
		if (Legacy.FindCommand(Key)) return Collision();
		if (Help) return FConsoleCommandResult::Success(std::format("{}: {}\nUsage: {}", Key, Tool->Description, ToolUsage(Key, *Tool)));

		if (!Endpoint) return FConsoleCommandResult::Failure("The editor tool service is unavailable.");
		auto Tokens = TokenizeToolText(Line);
		if (!Tokens) return FConsoleCommandResult::Failure(Tokens.error());
		if (Tokens->empty() || Tokens->front() != Key)
			return FConsoleCommandResult::Failure("Write the command name exactly; tool addresses are case-sensitive.");
		auto Arguments = ParseConsoleToolArguments(*Tool, std::span<const std::string>(*Tokens).subspan(1));
		if (!Arguments) return FConsoleCommandResult::Failure(Arguments.error());
		FToolRequest Request{std::move(Address), Tool->ContractVersion, std::move(*Arguments)};
		if (Tools->CanCallNow()) return FormatConsoleToolResult(Tools->CallNow(Request, EToolSource::Console));
		if (Pending.size() >= 256) return FConsoleCommandResult::Failure("Console pending receipt capacity exceeded.");
		auto Submitted = Endpoint->Submit(Request, EToolSource::Console);
		if (!Submitted) return FConsoleCommandResult::Failure(Submitted.error().Message);
		Pending.push_back(*Submitted);
		return FConsoleCommandResult::Success("Queued invocation " + ReceiptName(*Submitted));
	}
	auto FConsoleToolAdapter::Poll() -> std::vector<FConsoleCommandResult>
	{
		require(IsInGameThread());
		std::vector<FConsoleCommandResult> Results;
		if (!Endpoint) return Results;
		std::erase_if(Pending, [&](const auto& Item) {
			auto Receipt = Endpoint->GetInvocation(Item);
			if (Receipt && (Receipt->State == EToolInvocationState::Queued || Receipt->State == EToolInvocationState::Running)) return false;
			auto Result = Receipt && Receipt->Result ? FormatConsoleToolResult(*Receipt->Result)
				: FConsoleCommandResult::Failure(Receipt ? "Invocation result expired." : Receipt.error().Message);
			Result.Message = "Invocation " + ReceiptName(Item) + ": " + Result.Message;
			Results.push_back(std::move(Result));
			return true;
		});
		return Results;
	}
}
