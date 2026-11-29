#pragma once

#include "Misc/CoreStd.h"

namespace Durin
{
	template <typename Signature>
	class TFunctionWithContext;

	// Borrows a callable for synchronous invocation. Copies borrow the same target.
	// A temporary callable is valid through the full expression containing the call.
	template <typename R, typename... Args>
	class TFunctionWithContext<R(Args...)>
	{
	public:
		using FunctionType = R(const void*, Args...);

		constexpr TFunctionWithContext(std::nullptr_t = nullptr) noexcept {}
		constexpr explicit TFunctionWithContext(FunctionType* InFunction, const void* InContext) noexcept
			: Function(InFunction), Context(InContext) {}

		template <typename F>
			requires (!std::is_same_v<std::remove_cvref_t<F>, TFunctionWithContext>
				&& std::is_invocable_r_v<R, F&, Args...>)
		TFunctionWithContext(F&& Callable) noexcept
		{
			using FTarget = std::remove_cvref_t<F>;
			if constexpr (std::is_pointer_v<FTarget>)
			{
				if (Callable) Bind(*Callable);
			}
			else
			{
				if constexpr (std::is_same_v<FTarget, std::function<R(Args...)>> || std::is_member_pointer_v<FTarget>)
				{
					if (!Callable) return;
				}
				Bind(Callable);
			}
		}

		constexpr explicit operator bool() const noexcept { return Function != nullptr; }
		constexpr auto GetFunction() const noexcept -> FunctionType* { return Function; }
		constexpr auto GetContext() const noexcept -> const void* { return Context; }

		auto operator()(Args... Arguments) const -> R
		{
			return Function(Context, std::forward<Args>(Arguments)...);
		}

	private:
		template <typename F>
		auto Bind(F& Target) noexcept -> void
		{
			// For a free function, keep its address rather than borrowing a pointer variable.
			Context = const_cast<const void*>(reinterpret_cast<const volatile void*>(std::addressof(Target)));
			Function = [](const void* Address, Args... Arguments) -> R {
				auto& Callable = *reinterpret_cast<F*>(const_cast<void*>(Address));
				if constexpr (std::is_void_v<R>)
					std::invoke(Callable, std::forward<Args>(Arguments)...);
				else
					return std::invoke(Callable, std::forward<Args>(Arguments)...);
			};
		}

		FunctionType* Function = nullptr;
		const void* Context = nullptr;
	};
}
