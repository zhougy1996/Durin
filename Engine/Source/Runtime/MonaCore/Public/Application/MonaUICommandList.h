#pragma once

#include "Application/MonaInputBindingManager.h"

namespace Durin
{
	struct FMonaUIActionState
	{
		bool bEnabled = false;
		bool bChecked = false;
		bool bVisible = true;
		auto operator==(const FMonaUIActionState&) const -> bool = default;
	};

	struct FMonaUIAction
	{
		std::function<void()> Execute;
		std::function<bool()> CanExecute;
		bool bRepeat = false;
		std::function<bool()> IsChecked;
		std::function<bool()> IsVisible;

		auto QueryState(const auto& Current) const -> FMonaUIActionState
		{
			if (IsVisible)
			{
				const bool Show = IsVisible();
				if (!Current()) return {};
				if (!Show) return {.bVisible = false};
			}
			const bool Enabled = !CanExecute || CanExecute();
			if (!Current()) return {};
			if (!IsChecked) return {Enabled, false};
			const bool Checked = IsChecked();
			if (!Current()) return {};
			return {Enabled, Checked};
		}
	};

	enum class EMonaCommandResult { Absent, Blocked, Executed };

	// Each list has one fixed enclosing scope. Only absence continues to the parent.
	class FMonaUICommandList final
	{
	public:
		using FGuard = std::function<bool()>;
		using FCapture = std::function<FGuard()>;

		explicit FMonaUICommandList(std::weak_ptr<const FMonaUICommandList> InParent = {}, FCapture InCapture = {})
			: Parent(std::move(InParent)), Capture(std::move(InCapture)) {}
		~FMonaUICommandList()
		{
			for (auto& Binding : Bindings) Binding->bMapped = false;
		}
		FMonaUICommandList(const FMonaUICommandList&) = delete;
		auto operator=(const FMonaUICommandList&) -> FMonaUICommandList& = delete;

		auto MapAction(FMonaUICommand Command, FMonaUIAction Action) -> bool
		{
			if (!Command || !Command->bRegistered || !Action.Execute) return false;
			for (const auto& Binding : Bindings)
				if (Binding->Command == Command || (Command->ActiveChord.Key != EKey::None
					&& Binding->Command->bRegistered && Binding->Command->ActiveChord == Command->ActiveChord)) return false;
			Bindings.push_back(std::make_shared<FBinding>(std::move(Command), std::move(Action)));
			return true;
		}

		auto UnmapAction(const FMonaUICommand& Command) -> bool
		{
			return std::erase_if(Bindings, [&](const auto& Binding) {
				if (Binding->Command != Command) return false;
				Binding->bMapped = false;
				return true;
			}) != 0;
		}

		auto CanExecuteAction(const FMonaUICommand& Command, const FGuard& Current = {}) const -> bool
		{
			return Resolve(Command, false, Current).has_value();
		}

		// Read presentation from one binding. Each delegate can retire its target.
		auto QueryActionState(const FMonaUICommand& Command) const -> FMonaUIActionState
		{
			const auto Guard = CaptureTarget();
			if (Guard && !Guard()) return {};
			auto Binding = Find(Command);
			if (!Binding) return {};
			return Binding->Action.QueryState([&] { return Binding->IsCurrent(Guard); });
		}

		auto CaptureTarget() const -> FGuard
		{
			if (Capture) return Capture();
			auto Outer = Parent.lock();
			return Outer ? Outer->CaptureTarget() : FGuard{};
		}

		auto FindCommand(std::string_view Context, std::string_view Name) const -> FMonaUICommand
		{
			for (const auto& Binding : Bindings)
				if (Binding->Command->bRegistered && Binding->Command->Context == Context && Binding->Command->Name == Name)
					return Binding->Command;
			auto Outer = Parent.lock();
			return Outer ? Outer->FindCommand(Context, Name) : nullptr;
		}

		auto Dispatch(const FMonaUICommand& Command, const FGuard& Current = {}) const -> EMonaCommandResult
		{
			return Invoke(Resolve(Command, false, Current));
		}

		auto DispatchChord(FMonaInputChord Chord, bool bRepeat, const FGuard& Current = {}) const -> EMonaCommandResult
		{
			if (Chord.Key == EKey::None) return EMonaCommandResult::Absent;
			return Invoke(Resolve(Chord, bRepeat, Current));
		}

		auto TryExecuteAction(const FMonaUICommand& Command) const -> bool
		{
			return Dispatch(Command) == EMonaCommandResult::Executed;
		}

		auto ProcessCommandBindings(FMonaInputChord Chord, bool bRepeat) const -> bool
		{
			return DispatchChord(Chord, bRepeat) == EMonaCommandResult::Executed;
		}

	private:
		struct FBinding
		{
			FMonaUICommand Command;
			FMonaUIAction Action;
			bool bMapped = true;

			auto CanExecute() const -> bool { return !Action.CanExecute || Action.CanExecute(); }
			auto IsCurrent(const FGuard& Guard, const FGuard& Current = {}) const -> bool
			{
				return bMapped && Command->bRegistered && (!Current || Current()) && (!Guard || Guard());
			}
		};
		std::weak_ptr<const FMonaUICommandList> Parent;
		FCapture Capture;
		std::vector<std::shared_ptr<FBinding>> Bindings;

		using FResolved = std::expected<std::shared_ptr<const FBinding>, EMonaCommandResult>;

		static auto Invoke(const FResolved& Result) -> EMonaCommandResult
		{
			if (!Result) return Result.error();
			(*Result)->Action.Execute();
			return EMonaCommandResult::Executed;
		}

		template<typename T>
		auto Find(const T& Key) const -> std::shared_ptr<const FBinding>
		{
			for (const auto& Binding : Bindings)
			{
				if (!Binding->Command->bRegistered) continue;
				if constexpr (std::is_same_v<T, FMonaInputChord>)
				{
					if (Binding->Command->ActiveChord == Key) return Binding;
				}
				else if (Binding->Command == Key) return Binding;
			}
			auto Outer = Parent.lock();
			return Outer ? Outer->Find(Key) : nullptr;
		}

		template<typename T>
		auto Resolve(T Key, bool bRepeat, const FGuard& Current) const -> FResolved
		{
			using enum EMonaCommandResult;
			const auto Guard = CaptureTarget();
			if ((Current && !Current()) || (Guard && !Guard())) return std::unexpected(Blocked);
			auto Binding = Find(Key);
			if (!Binding) return std::unexpected(Absent);

			// Pin callbacks, but never execute a removed binding or a stale target.
			if ((bRepeat && !Binding->Action.bRepeat) || !Binding->CanExecute()
				|| !Binding->IsCurrent(Guard, Current)) return std::unexpected(Blocked);
			if constexpr (std::is_same_v<T, FMonaInputChord>)
				if (Binding->Command->ActiveChord != Key) return std::unexpected(Blocked);
			return Binding;
		}
	};
}
