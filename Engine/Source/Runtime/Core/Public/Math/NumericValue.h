#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	// Preserve the full integer domain while a numeric value crosses type-erased APIs.
	class FNumericValue
	{
	public:
		FNumericValue(double In = 0.) : Value(In) {}
		template<std::signed_integral T> FNumericValue(T In) : Value(int64(In)) {}
		template<std::unsigned_integral T> FNumericValue(T In) : Value(uint64(In)) {}

		auto IsFinite() const -> bool
		{
			const auto* Real = std::get_if<double>(&Value);
			return !Real || std::isfinite(*Real);
		}

		auto AsDouble() const -> double
		{
			return std::visit([](auto Number) { return static_cast<double>(Number); }, Value);
		}

		template<std::integral T>
		auto AsInteger() const -> std::optional<T>
		{
			return std::visit([](auto Number) -> std::optional<T> {
				if constexpr (std::floating_point<decltype(Number)>)
				{
					// The exclusive upper bound is exact even when max() rounds up.
					if (!std::isfinite(Number) || std::trunc(Number) != Number
						|| Number < static_cast<double>(std::numeric_limits<T>::lowest())
						|| Number >= std::ldexp(1., std::numeric_limits<T>::digits)) return {};
				}
				else if (!std::in_range<T>(Number)) return {};
				return static_cast<T>(Number);
			}, Value);
		}

		auto Visit(auto&& Visitor) const -> decltype(auto) { return std::visit(Visitor, Value); }

		auto ToString(int Precision = -1) const -> std::string
		{
			return Visit([&](auto Number) {
				if constexpr (std::floating_point<decltype(Number)>)
					if (Precision >= 0) return std::format("{:.{}f}", Number, Precision);
				return std::format("{}", Number);
			});
		}

		auto operator<=>(const FNumericValue& Other) const -> std::partial_ordering
		{
			return std::visit([](auto A, auto B) -> std::partial_ordering {
				if constexpr (std::integral<decltype(A)> && std::integral<decltype(B)>)
				{
					if (std::cmp_equal(A, B)) return std::partial_ordering::equivalent;
					return std::cmp_less(A, B) ? std::partial_ordering::less : std::partial_ordering::greater;
				}
				else if constexpr (std::integral<decltype(A)>) return Compare(A, B);
				else if constexpr (std::integral<decltype(B)>) return 0 <=> Compare(B, A);
				else return A <=> B;
			}, Value, Other.Value);
		}
		auto operator==(const FNumericValue& Other) const -> bool { return (*this <=> Other) == 0; }

	private:
		template<std::integral T>
		static auto Compare(T Integer, double Real) -> std::partial_ordering
		{
			if (auto Exact = FNumericValue(Real).AsInteger<T>()) return Integer <=> *Exact;
			if (Real >= std::ldexp(1., std::numeric_limits<T>::digits)) return std::partial_ordering::less;
			return static_cast<double>(Integer) <=> Real;
		}

		std::variant<double, int64, uint64> Value;
	};
}
