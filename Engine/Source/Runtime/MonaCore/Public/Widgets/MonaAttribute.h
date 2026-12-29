#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	// MeasureLeaf is for content changes that affect layout only through the leaf's desired size.
	enum class EMonaInvalidateWidgetReason
	{
		Paint, Layout, Arrange, MeasureLeaf, ChildOrder, Visibility, Clipping, Scale, Volatility, Scroll, None
	};

	class MWidget;

	// Public argument. A constant has no registration or update cost.
	template<typename T>
	class TAttribute
	{
	public:
		using FGetter = std::function<T()>;
		TAttribute() = default;
		template<typename U> requires std::convertible_to<U, T>
		TAttribute(U&& Value) : Source(std::in_place_index<0>, std::forward<U>(Value)) {}
		static auto CreateLambda(FGetter Read) -> TAttribute { return TAttribute(std::move(Read)); }
		template<typename U, typename F>
		static auto CreateWeak(std::weak_ptr<U> Owner, F Read, T Fallback = {}) -> TAttribute
		{
			return CreateLambda([Owner = std::move(Owner), Read = std::move(Read), Fallback = std::move(Fallback)]() -> T {
				if (auto Live = Owner.lock()) return Read(*Live);
				return Fallback;
			});
		}
		auto IsBound() const -> bool { return Source.index() == 1; }
		auto Get() const & -> T { return IsBound() ? std::get<1>(Source)() : std::get<0>(Source); }
		auto Get() && -> T { return IsBound() ? std::get<1>(Source)() : std::move(std::get<0>(Source)); }

		// Preserve constant arguments when adapting an input to widget storage.
		template<typename F>
		auto Transform(F Convert) const & { return TAttribute(*this).Transform(std::move(Convert)); }
		template<typename F>
		auto Transform(F Convert) &&
		{
			using U = std::decay_t<std::invoke_result_t<F, T>>;
			if (!IsBound()) return TAttribute<U>(Convert(std::move(*this).Get()));
			return TAttribute<U>::CreateLambda([Read = std::move(std::get<1>(Source)), Convert = std::move(Convert)] {
				return Convert(Read());
			});
		}

	private:
		explicit TAttribute(FGetter Read) : Source(std::in_place_index<1>, std::move(Read)) {}
		std::variant<T, FGetter> Source;
	};

	// Stored on the widget. Only a bound member allocates a getter. Its address
	// identifies the registration, so a literal assignment also removes the binding.
	// A composite attribute can control visibility without invalidating layout for every change.
	template<typename T, EMonaInvalidateWidgetReason Reason, bool AffectsVisibility = Reason == EMonaInvalidateWidgetReason::Visibility>
	class TMonaAttribute
	{
	public:
		explicit TMonaAttribute(T Initial = {}) : Value(std::move(Initial)) {}
		DURIN_NONCOPYABLE(TMonaAttribute)
		auto Get() const -> const T& { return Value; }

		template<typename F>
		auto Assign(MWidget& Owner, TAttribute<T> Source, F Changed,
			std::source_location Site = std::source_location::current()) -> void;
		auto Assign(MWidget& Owner, TAttribute<T> Source, std::source_location Site = std::source_location::current()) -> void
		{
			Assign(Owner, std::move(Source), [](const T&) {}, Site);
		}

	private:
		T Value;
	};
}
