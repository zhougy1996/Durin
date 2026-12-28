#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	// A bound value is read on mount and explicit invalidation. Only opt into live
	// evaluation for sources which cannot notify the widget (e.g. external revisions).
	template<typename T>
	class TAttribute
	{
	public:
		using FGetter = std::function<T()>;
		explicit TAttribute(T Value) : Source(std::move(Value)) {}
		static auto CreateLambda(FGetter Read) -> TAttribute { return TAttribute(std::move(Read), false); }
		static auto CreateLive(FGetter Read) -> TAttribute { return TAttribute(std::move(Read), true); }
		auto IsBound() const -> bool { return Source.index() == 1; }
		auto IsLive() const -> bool { return Live; }
		auto Get() const -> T { return IsBound() ? std::get<1>(Source)() : std::get<0>(Source); }

	private:
		TAttribute(FGetter Read, bool InLive) : Source(std::move(Read)), Live(InLive) {}
		std::variant<T, FGetter> Source;
		bool Live = false;
	};
}
