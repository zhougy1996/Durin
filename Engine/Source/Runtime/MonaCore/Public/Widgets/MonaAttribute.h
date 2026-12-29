#pragma once

#include "CoreMinimal.h"
#include "MonaCoreAPI.h"

namespace Durin
{
	// MeasureLeaf is for content changes that affect layout only through the leaf's desired size.
	enum class EMonaInvalidateWidgetReason
	{
		Paint, Layout, Arrange, MeasureLeaf, ChildOrder, Visibility, Clipping, Scale, PaintSelf, Scroll, None
	};

	class MWidget;

	// Static names and prerequisites belong to the declaring type. Order is compiled once.
	struct FMonaAttributeDefinition
	{
		std::string_view Name;
		std::string_view Prerequisite;
		EMonaInvalidateWidgetReason Reason = EMonaInvalidateWidgetReason::None;
		bool AffectsVisibility = false;
		void (*OnChanged)(MWidget&) = nullptr;
		const void* (*Address)(const MWidget&) = nullptr;
		size_t Order = 0;
	};

	class FMonaAttributeDescriptor
	{
	public:
		MONACORE_API explicit FMonaAttributeDescriptor(std::initializer_list<FMonaAttributeDefinition> Definitions);
		MONACORE_API FMonaAttributeDescriptor(const FMonaAttributeDescriptor& Parent,
			std::initializer_list<FMonaAttributeDefinition> Definitions);
		MONACORE_API auto Find(const MWidget& Owner, const void* Member) const -> const FMonaAttributeDefinition*;

		template<auto Field>
		static auto Member(FMonaAttributeDefinition Definition) -> FMonaAttributeDefinition
		{
			using Owner = decltype(DeclaringClass(Field));
			Definition.Address = [](const MWidget& Widget) -> const void* {
				return &(static_cast<const Owner&>(Widget).*Field);
			};
			return Definition;
		}
		auto GetError() const -> const std::string& { return Error; }

	private:
		template<typename Owner, typename T>
		static auto DeclaringClass(T Owner::*) -> Owner;
		auto Resolve() -> void;
		std::vector<FMonaAttributeDefinition> Entries;
		std::string Error;
	};

	// Public argument. A constant has no registration or update cost.
	template<typename T>
	class TAttribute
	{
	public:
		using FGetter = std::function<T()>;
		TAttribute() = default;
		template<typename U> requires std::convertible_to<U, T>
		TAttribute(U&& Value) : Source(std::in_place_index<0>, static_cast<T>(std::forward<U>(Value))) {}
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
		explicit TAttribute(FGetter Read)
			: Source(std::in_place_index<1>, std::move(Read)) {}
		std::variant<T, FGetter> Source;
	};

	// Stored on the widget. Only a bound member allocates a getter. Its address
	// identifies the registration, so a literal assignment also removes the binding.
	// A composite attribute can control visibility without invalidating layout for every change.
	template<typename T, EMonaInvalidateWidgetReason Reason = EMonaInvalidateWidgetReason::None,
		bool AffectsVisibility = Reason == EMonaInvalidateWidgetReason::Visibility, typename Compare = std::equal_to<>>
	class TMonaAttribute
	{
	public:
		explicit TMonaAttribute(T Initial = {}) : Value(std::move(Initial)) {}
		DURIN_NONCOPYABLE(TMonaAttribute)
		auto Get() const -> const T& { return Value; }
		// Commit a local edit without replacing the external source.
		auto SetLocal(MWidget& Owner, T Next) -> bool;

		template<typename F>
		auto Assign(MWidget& Owner, TAttribute<T> Source, F Changed) -> void;
		auto Assign(MWidget& Owner, TAttribute<T> Source) -> void
		{
			Assign(Owner, std::move(Source), [](const T&) {});
		}

	private:
		auto Store(MWidget& Owner, T Next, const FMonaAttributeDefinition& Definition) -> bool;
		T Value;
	};
}
