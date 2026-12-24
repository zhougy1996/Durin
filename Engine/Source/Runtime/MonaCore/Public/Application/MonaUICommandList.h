#pragma once

#include "Application/MonaInputBindingManager.h"

namespace Durin
{
	struct FMonaUIAction
	{
		std::function<void()> Execute;
		std::function<bool()> CanExecute;
		bool bRepeat = false;
	};

	// One enclosing scope, fixed at construction. A local match shadows it even when disabled.
	class FMonaUICommandList final
	{
	public:
		explicit FMonaUICommandList(std::weak_ptr<const FMonaUICommandList> InParent = {})
			: Parent(std::move(InParent)) {}
		FMonaUICommandList(const FMonaUICommandList&) = delete;
		auto operator=(const FMonaUICommandList&) -> FMonaUICommandList& = delete;

		auto MapAction(FMonaUICommand Command, FMonaUIAction Action) -> bool
		{
			if (!Command || !Command->bRegistered || !Action.Execute) return false;
			for (const auto& Binding : Bindings)
				if (Binding.Command == Command
					|| (Command->ActiveChord.Key != EKey::None && Binding.Command->bRegistered && Binding.Command->ActiveChord == Command->ActiveChord)) return false;
			Bindings.push_back({std::move(Command), std::make_shared<FMonaUIAction>(std::move(Action))});
			return true;
		}

		auto UnmapAction(const FMonaUICommand& Command) -> bool
		{
			return std::erase_if(Bindings, [&](const auto& Binding) { return Binding.Command == Command; }) != 0;
		}

		auto CanExecuteAction(const FMonaUICommand& Command) const -> bool
		{
			const auto Action = Find(Command);
			return Action && (!Action->CanExecute || Action->CanExecute());
		}

		auto TryExecuteAction(const FMonaUICommand& Command) const -> bool
		{
			return Invoke(Find(Command), false);
		}

		auto ProcessCommandBindings(FMonaInputChord Chord, bool bRepeat) const -> bool
		{
			return Chord.Key != EKey::None && Invoke(Find(Chord), bRepeat);
		}

	private:
		struct FBinding
		{
			FMonaUICommand Command;
			std::shared_ptr<const FMonaUIAction> Action;
		};
		std::weak_ptr<const FMonaUICommandList> Parent;
		std::vector<FBinding> Bindings;

		// Pin the action through dispatch. Its callback may remove the binding or close the view.
		template<typename T>
		auto Find(const T& Key) const -> std::shared_ptr<const FMonaUIAction>
		{
			for (const auto& Binding : Bindings)
			{
				if (!Binding.Command->bRegistered) continue;
				if constexpr (std::is_same_v<T, FMonaInputChord>)
				{
					if (Binding.Command->ActiveChord == Key) return Binding.Action;
				}
				else if (Binding.Command == Key) return Binding.Action;
			}
			auto Outer = Parent.lock();
			return Outer ? Outer->Find(Key) : nullptr;
		}

		static auto Invoke(const std::shared_ptr<const FMonaUIAction>& Action, bool bRepeat) -> bool
		{
			if (!Action || (bRepeat && !Action->bRepeat) || (Action->CanExecute && !Action->CanExecute())) return false;
			Action->Execute();
			return true;
		}
	};
}
