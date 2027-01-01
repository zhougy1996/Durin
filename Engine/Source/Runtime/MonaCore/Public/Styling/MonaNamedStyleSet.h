#pragma once

#include "CoreMinimal.h"
#include "Containers/ArrayView.h"
#include "MonaCoreAPI.h"
#include <typeindex>

namespace Durin
{
	class FMonaImageData;
	class FMonaStyleSetBuilder;

	// Style values have a stable name across modules and a valid default value.
	// Values containing artwork also enumerate their immutable images via GetResources().
	template<typename T>
	concept CMonaStyleValue = std::default_initializable<T> && std::copy_constructible<T>
		&& requires(const T& Value)
		{
			{ T::StyleTypeName() } -> std::same_as<FName>;
			{ Value.IsValid() } -> std::same_as<bool>;
		};

	class FMonaNamedStyleSet final
	{
	public:
		using FRevision = std::shared_ptr<const FMonaNamedStyleSet>;
		using FImages = std::vector<std::shared_ptr<const FMonaImageData>>;

		auto GetName() const -> FName { return Name; }
		auto GetFallbackKeys() const -> TConstArrayView<FName> { return FallbackKeys; }
		MONACORE_API auto GetResources() const -> FImages;

		// Borrowed values remain valid while the caller retains this revision.
		template<CMonaStyleValue T>
		auto FindWidgetStyle(FName Key) const -> const T*
		{
			return static_cast<const T*>(Lookup(Key, T::StyleTypeName(), typeid(T), false));
		}

		template<CMonaStyleValue T>
		auto GetWidgetStyle(FName Key) const -> const T&
		{
			if (const auto* Value = Lookup(Key, T::StyleTypeName(), typeid(T), true))
				return *static_cast<const T*>(Value);
			static const T Default{};
			return Default;
		}

	private:
		friend class FMonaStyleSetBuilder;
		struct FEntry
		{
			FName Type;
			std::type_index NativeType;
			std::shared_ptr<const void> Value;
			FImages Images;

			auto Matches(FName Expected, std::type_index Native) const -> bool
			{
				return Type == Expected && NativeType == Native;
			}
		};

		FMonaNamedStyleSet(FName InName, FRevision InParent)
			: Name(InName), Parent(std::move(InParent)) {}
		auto FindEntry(FName Key) const -> const FEntry*;
		MONACORE_API auto Lookup(FName Key, FName Type, std::type_index NativeType, bool Required) const -> const void*;

		FName Name;
		FRevision Parent;
		std::unordered_map<FName, FEntry> Entries;
		std::vector<FName> FallbackKeys;
		mutable std::mutex DiagnosticLock;
		mutable std::unordered_map<FName, std::unordered_set<FName>> Reported;
	};

	class FMonaStyleSetBuilder final
	{
	public:
		MONACORE_API explicit FMonaStyleSetBuilder(FName Name, FMonaNamedStyleSet::FRevision Parent = {});

		// A rejected insert leaves the draft unchanged. Invalid data uses the type default
		// and records the key so publishers can reject the candidate before replacement.
		template<CMonaStyleValue T>
		auto Add(FName Key, T Value) -> bool
		{
			const bool Fallback = !Value.IsValid();
			auto Effective = Fallback ? std::make_shared<const T>() : std::make_shared<const T>(std::move(Value));
			if (Fallback && !Effective->IsValid()) return false;
			FMonaNamedStyleSet::FImages Images;
			if constexpr (requires { Effective->GetResources(); })
				for (const auto& Image : Effective->GetResources())
					if (Image) Images.push_back(Image);
			return Insert(Key, {T::StyleTypeName(), typeid(T), std::move(Effective), std::move(Images)}, Fallback);
		}

		// Consumes the draft. An invalid set name or repeated ancestor name yields null.
		MONACORE_API auto Build() -> FMonaNamedStyleSet::FRevision;

	private:
		MONACORE_API auto Insert(FName Key, FMonaNamedStyleSet::FEntry Entry, bool Fallback) -> bool;
		std::unique_ptr<FMonaNamedStyleSet> Draft;
	};
}
