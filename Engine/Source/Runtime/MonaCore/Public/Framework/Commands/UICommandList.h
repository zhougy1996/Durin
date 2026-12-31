#pragma once

#include "CoreMinimal.h"
#include "Framework/Commands/InputBindingManager.h"

namespace Durin
{
	struct FUIActionState
	{
		bool bEnabled = false;
		bool bChecked = false;
		bool bVisible = true;
		auto operator==(const FUIActionState&) const -> bool = default;
	};

	struct FUIAction
	{
		std::function<void()> Execute;
		std::function<bool()> CanExecute;
		bool bRepeat = false;
		std::function<bool()> IsChecked;
		std::function<bool()> IsVisible;

		// State delegates only read the target. Execute may change or remove the mapping.
		auto IsEnabled() const -> bool { return !CanExecute || CanExecute(); }

		auto QueryState() const -> FUIActionState
		{
			if (IsVisible && !IsVisible()) return {.bVisible = false};
			return {IsEnabled(), IsChecked && IsChecked()};
		}
	};

	enum class EMonaCommandResult { Absent, Blocked, Executed };

	// Each list has one fixed enclosing scope. Only absence continues to the parent.
	class FUICommandList final
	{
	public:
		using FGuard = std::function<bool()>;
		using FCapture = std::function<FGuard()>;

		explicit FUICommandList(std::weak_ptr<const FUICommandList> InParent = {}, FCapture InCapture = {})
			: Parent(std::move(InParent)), Capture(std::move(InCapture)) {}
		FUICommandList(const FUICommandList&) = delete;
		auto operator=(const FUICommandList&) -> FUICommandList& = delete;

		auto MapAction(const std::shared_ptr<const FUICommandInfo>& Command, const FUIAction& Action) -> void
		{
			TryMapAction(Command, Action);
		}

		auto TryMapAction(std::shared_ptr<const FUICommandInfo> Command, FUIAction Action) -> bool
		{
			if (!Command || !Command->bRegistered || !Action.Execute) return false;
			for (const auto& Binding : Bindings)
				if (Binding->Command == Command || (Command->ActiveChord.Key != EKey::None
					&& Binding->Command->bRegistered && Binding->Command->ActiveChord == Command->ActiveChord)) return false;
			Bindings.push_back(std::make_shared<FBinding>(std::move(Command), std::move(Action)));
			return true;
		}

		auto UnmapAction(const std::shared_ptr<const FUICommandInfo>& Command) -> bool
		{
			return std::erase_if(Bindings, [&](const auto& Binding) { return Binding->Command == Command; }) != 0;
		}

		auto CanExecuteAction(const std::shared_ptr<const FUICommandInfo>& Command) const -> bool
		{
			const auto Binding = FindAction(Command);
			return Binding && Binding->Action.IsEnabled();
		}

		auto QueryActionState(const std::shared_ptr<const FUICommandInfo>& Command) const -> FUIActionState
		{
			const auto Binding = FindAction(Command);
			return Binding ? Binding->Action.QueryState() : FUIActionState{};
		}

		auto CaptureTarget() const -> FGuard
		{
			if (Capture) return Capture();
			auto Outer = Parent.lock();
			return Outer ? Outer->CaptureTarget() : FGuard{};
		}

		auto FindCommand(std::string_view Context, std::string_view Name) const -> std::shared_ptr<const FUICommandInfo>
		{
			for (const auto& Binding : Bindings)
				if (Binding->Command->bRegistered && Binding->Command->Context == Context && Binding->Command->Name == Name)
					return Binding->Command;
			auto Outer = Parent.lock();
			return Outer ? Outer->FindCommand(Context, Name) : nullptr;
		}

		auto Dispatch(const std::shared_ptr<const FUICommandInfo>& Command, const FGuard& Current = {}) const -> EMonaCommandResult
		{
			return DispatchImpl(Command, false, Current);
		}

		auto DispatchChord(FInputChord Chord, bool bRepeat, const FGuard& Current = {}) const -> EMonaCommandResult
		{
			if (Chord.Key == EKey::None) return EMonaCommandResult::Absent;
			return DispatchImpl(Chord, bRepeat, Current);
		}

		auto TryExecuteAction(const std::shared_ptr<const FUICommandInfo>& Command) const -> bool
		{
			return Dispatch(Command) == EMonaCommandResult::Executed;
		}

		auto ProcessCommandBindings(FInputChord Chord, bool bRepeat) const -> bool
		{
			return DispatchChord(Chord, bRepeat) == EMonaCommandResult::Executed;
		}

	private:
		struct FBinding
		{
			std::shared_ptr<const FUICommandInfo> Command;
			FUIAction Action;
		};
		std::weak_ptr<const FUICommandList> Parent;
		FCapture Capture;
		std::vector<std::shared_ptr<const FBinding>> Bindings;

		auto HasCurrentTarget() const -> bool
		{
			const auto Guard = CaptureTarget();
			return !Guard || Guard();
		}

		auto FindAction(const std::shared_ptr<const FUICommandInfo>& Command) const -> std::shared_ptr<const FBinding>
		{
			return HasCurrentTarget() ? Find(Command) : nullptr;
		}

		template<typename T>
		auto Find(const T& Key) const -> std::shared_ptr<const FBinding>
		{
			for (const auto& Binding : Bindings)
			{
				if (!Binding->Command->bRegistered) continue;
				if constexpr (std::is_same_v<T, FInputChord>)
				{
					if (Binding->Command->ActiveChord == Key) return Binding;
				}
				else if (Binding->Command == Key) return Binding;
			}
			auto Outer = Parent.lock();
			return Outer ? Outer->Find(Key) : nullptr;
		}

		template<typename T>
		auto DispatchImpl(const T& Key, bool bRepeat, const FGuard& Current) const -> EMonaCommandResult
		{
			using enum EMonaCommandResult;
			if ((Current && !Current()) || !HasCurrentTarget()) return Blocked;
			const auto Binding = Find(Key);
			if (!Binding) return Absent;
			if ((bRepeat && !Binding->Action.bRepeat) || !Binding->Action.IsEnabled()) return Blocked;
			Binding->Action.Execute();
			return Executed;
		}
	};
}
