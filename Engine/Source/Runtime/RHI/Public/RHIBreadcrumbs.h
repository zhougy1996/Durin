#pragma once

#include "CoreMinimal.h"
#include "Misc/StaticStringView.h"

#include <memory_resource>

namespace Durin
{
	namespace RHIPrivate
	{
		template<size_t N>
		struct TBreadcrumbLiteral
		{
			char Text[N];
			consteval TBreadcrumbLiteral(const char (&Value)[N]) { std::copy_n(Value, N, Text); }
		};

		inline auto CopyText(std::pmr::memory_resource& Arena, std::string_view Text) -> std::string_view
		{
			if (Text.empty()) return {};
			auto* Bytes = static_cast<char*>(Arena.allocate(Text.size(), alignof(char)));
			std::memcpy(Bytes, Text.data(), Text.size());
			return {Bytes, Text.size()};
		}

		template<typename T>
		auto BreadcrumbValue(const T& Value)
		{
			if constexpr (std::convertible_to<const T&, std::string_view>) return std::string_view(Value);
			else
			{
				static_assert(std::is_arithmetic_v<T>, "Breadcrumb arguments must be numbers or UTF-8 strings");
				return Value;
			}
		}

		template<typename T>
		auto CopyValue(std::pmr::memory_resource& Arena, T Value)
		{
			if constexpr (std::same_as<T, std::string_view>) return CopyText(Arena, Value);
			else return Value;
		}
	}

	// The typed payload exists only for formatted events. Arena allocations
	// are trivially destructible and never deleted through this interface.
	class FRHIBreadcrumbValues
	{
	public:
		virtual auto Render() const -> std::string = 0;
		virtual auto Store(std::pmr::memory_resource& Arena) const -> const FRHIBreadcrumbValues* = 0;

	protected:
		~FRHIBreadcrumbValues() = default;
	};

	struct FRHIBreadcrumbData
	{
		std::string_view Text;
		const FRHIBreadcrumbValues* Values = nullptr;

		auto Render(std::string& Scratch) const -> std::string_view
		{
			if (!Values) return Text;
			Scratch = Values->Render();
			return Scratch;
		}
	};

	// Only valid until BeginBreadcrumb snapshots the arguments into recording storage.
	class FRHIBreadcrumbInitializer final
	{
	public:
		constexpr FRHIBreadcrumbInitializer() = default;

		template<size_t N>
		consteval FRHIBreadcrumbInitializer(const char (&Literal)[N])
			: FRHIBreadcrumbInitializer(FStaticStringView(Literal)) {}

		constexpr FRHIBreadcrumbInitializer(FStaticStringView Name) : Data{Name.Get()}, bStatic(true) {}

		template<typename T>
			requires std::convertible_to<T&, std::string_view>
		constexpr FRHIBreadcrumbInitializer(T&& Value) : Data{std::string_view(Value)} {}

		auto Store(std::pmr::memory_resource& Arena) const -> FRHIBreadcrumbData
		{
			if (Data.Text.empty()) return {"Unnamed"};
			if (Data.Values) return {Data.Text, Data.Values->Store(Arena)};
			return {bStatic ? Data.Text : RHIPrivate::CopyText(Arena, Data.Text)};
		}

	private:
		template<RHIPrivate::TBreadcrumbLiteral, RHIPrivate::TBreadcrumbLiteral, typename>
		friend class TRHIBreadcrumb;

		FRHIBreadcrumbData Data;
		bool bStatic = false;
	};

	template<RHIPrivate::TBreadcrumbLiteral Name, RHIPrivate::TBreadcrumbLiteral Pattern, typename TValues>
	class TRHIBreadcrumb final : public FRHIBreadcrumbValues
	{
	public:
		explicit TRHIBreadcrumb(TValues InValues) : Values(InValues) {}

		operator FRHIBreadcrumbInitializer() const
		{
			FRHIBreadcrumbInitializer Result;
			Result.Data = {Name.Text, this};
			return Result;
		}

		auto Render() const -> std::string override
		{
			return std::apply([](const auto&... Args) { return std::format(Pattern.Text, Args...); }, Values);
		}

		auto Store(std::pmr::memory_resource& Arena) const -> const FRHIBreadcrumbValues* override
		{
			static_assert(std::is_trivially_destructible_v<TRHIBreadcrumb>);
			return std::apply([&](const auto&... Args) {
				return std::pmr::polymorphic_allocator<>(&Arena).new_object<TRHIBreadcrumb>(
					TValues{RHIPrivate::CopyValue(Arena, Args)...});
			}, Values);
		}

	private:
		TValues Values;
	};

	template<RHIPrivate::TBreadcrumbLiteral Name, RHIPrivate::TBreadcrumbLiteral Pattern, typename... T>
	auto RHIBreadcrumb(const T&... Args)
	{
		using TValues = std::tuple<decltype(RHIPrivate::BreadcrumbValue(Args))...>;
		return TRHIBreadcrumb<Name, Pattern, TValues>{TValues{RHIPrivate::BreadcrumbValue(Args)...}};
	}
}
