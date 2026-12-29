#pragma once

#include "CoreMinimal.h"
#include "Input/InputCoreTypes.h"
#include "MonaCoreAPI.h"

namespace Durin
{
	struct FInputChord
	{
		EKey Key = EKey::None;
		EKeyModFlags Mods = EKeyModFlags::None;
		MONACORE_API auto ToString() const -> std::string;
		auto operator==(const FInputChord&) const -> bool = default;
	};

	inline constexpr FInputChord MonaSelectAllChord{EKey::A, EKeyModFlags::Control};

	struct FBindingContext
	{
		std::string Name;
		std::string Parent;
	};

	struct FUICommandInfo
	{
		std::string Context;
		std::string Name;
		FInputChord DefaultChord;
		FInputChord ActiveChord;
		bool bRegistered = true;
		std::string Label;
		std::string CheckedLabel;
		auto GetLabel(bool Checked = false) const -> const std::string&
		{
			if (Checked && !CheckedLabel.empty()) return CheckedLabel;
			return Label.empty() ? Name : Label;
		}
	};

	// The workspace owns registration. Lists retain command identity, never a copy of the active chord.
	class FInputBindingManager final
	{
	public:
		FInputBindingManager() = default;
		FInputBindingManager(const FInputBindingManager&) = delete;
		auto operator=(const FInputBindingManager&) -> FInputBindingManager& = delete;
		~FInputBindingManager()
		{
			for (auto& Command : Commands) Command->bRegistered = false;
		}

		auto RegisterContext(FBindingContext Context) -> bool
		{
			if (Context.Name.empty() || FindContext(Context.Name)
				|| (!Context.Parent.empty() && !FindContext(Context.Parent))) return false;
			Contexts.push_back(std::move(Context));
			return true;
		}

		auto UnregisterContext(std::string_view Name) -> bool
		{
			if (!FindContext(Name) || std::ranges::any_of(Contexts, [&](const auto& Entry) { return Entry.Parent == Name; }))
				return false;
			std::erase_if(Commands, [&](const auto& Command) {
				if (Command->Context != Name) return false;
				Command->bRegistered = false;
				return true;
			});
			std::erase_if(Contexts, [&](const auto& Entry) { return Entry.Name == Name; });
			return true;
		}

		auto RegisterCommand(std::string Context, std::string Name, FInputChord Default = {},
			std::string Label = {}, std::string CheckedLabel = {}) -> std::shared_ptr<const FUICommandInfo>
		{
			if (!FindContext(Context) || Name.empty() || FindCommand(Context, Name)
				|| !Available(Context, Default, nullptr)) return {};
			auto Command = std::make_shared<FUICommandInfo>(std::move(Context), std::move(Name), Default, Default);
			Command->Label = std::move(Label);
			Command->CheckedLabel = std::move(CheckedLabel);
			Commands.push_back(Command);
			return Command;
		}

		auto FindCommand(std::string_view Context, std::string_view Name) const -> std::shared_ptr<const FUICommandInfo>
		{
			for (const auto& Command : Commands)
				if (Command->Context == Context && Command->Name == Name) return Command;
			return {};
		}

		auto FindCommand(std::string_view Context, FInputChord Chord) const -> std::shared_ptr<const FUICommandInfo>
		{
			if (Chord.Key == EKey::None) return {};
			for (const auto& Command : Commands)
				if (Command->Context == Context && Command->ActiveChord == Chord) return Command;
			return {};
		}

		// Input follows the active context toward the root. Sibling contexts never participate.
		auto ResolveChord(std::string_view Context, FInputChord Chord) const -> std::shared_ptr<const FUICommandInfo>
		{
			for (auto* Entry = FindContext(Context); Entry; Entry = FindContext(Entry->Parent))
				if (auto Command = FindCommand(Entry->Name, Chord)) return Command;
			return {};
		}

		// An empty chord unbinds keyboard input. Direct invocation remains available.
		auto SetActiveChord(const std::shared_ptr<const FUICommandInfo>& Command, FInputChord Chord) -> bool
		{
			if (!Command) return false;
			for (auto& Entry : Commands)
				if (Entry == Command)
				{
					if (!Available(Entry->Context, Chord, Entry.get())) return false;
					Entry->ActiveChord = Chord;
					return true;
				}
			return false;
		}

	private:
		auto FindContext(std::string_view Name) const -> const FBindingContext*
		{
			for (const auto& Entry : Contexts)
				if (Entry.Name == Name) return &Entry;
			return nullptr;
		}

		auto Inherits(std::string_view Name, std::string_view Ancestor) const -> bool
		{
			for (auto* Entry = FindContext(Name); Entry; Entry = FindContext(Entry->Parent))
				if (Entry->Name == Ancestor) return true;
			return false;
		}

		auto Available(std::string_view Context, FInputChord Chord, const FUICommandInfo* Existing) const -> bool
		{
			if (Chord.Key == EKey::None) return Chord.Mods == EKeyModFlags::None;
			for (const auto& Other : Commands)
			{
				if (Other.get() == Existing) continue;
				if (Other->ActiveChord != Chord && (Existing || Other->DefaultChord != Chord)) continue;
				if (Inherits(Context, Other->Context) || Inherits(Other->Context, Context)) return false;
			}
			return true;
		}

		std::vector<FBindingContext> Contexts;
		std::vector<std::shared_ptr<FUICommandInfo>> Commands;
	};
}
