#pragma once

#include "CoreMinimal.h"
#include "DObject/ValueOps.h"

namespace Durin
{
	enum class EContainerOpResult : uint8
	{
		Success,
		Unsupported,
		InvalidInput,
		OutOfRange,
		NotFound,
		DuplicateKey,
		EquivalentKey,
		AllocationFailure,
		ConstructionFailure,
		BackendRejected
	};

	using FArrayConstVisitor = bool (*)(void* Context, uint64 Index, const void* Element);
	using FArrayMutableVisitor = bool (*)(void* Context, uint64 Index, void* Element);
	using FMapConstVisitor = bool (*)(void* Context, const void* Key, const void* Value);
	using FMapMutableVisitor = bool (*)(void* Context, const void* Key, void* Value);

	class FContainerBinding : public FStorageOps
	{
	protected:
		template<typename Container>
		explicit FContainerBinding(std::type_identity<Container>);
		FContainerBinding(const FContainerBinding&) = delete;
		auto operator=(const FContainerBinding&) -> FContainerBinding& = delete;

		uint64 (*Num)(const void* Container) = nullptr;
		EContainerOpResult (*Clear)(void* Container) = nullptr;
		EContainerOpResult (*Commit)(void* Destination, void* Detached) = nullptr;
	};

	class FArrayBinding final : public FContainerBinding
	{
	public:
		template<typename Container>
		static auto Get() -> const FArrayBinding*
		{
			static const FArrayBinding Binding{std::type_identity<Container>{}};
			return &Binding;
		}

	private:
		friend class FArrayProperty;
		template<typename> friend class TScriptArrayHelper;

		template<typename T>
		explicit FArrayBinding(std::type_identity<std::vector<T>> Type);

		EContainerOpResult (*VisitConst)(const void* Container, FArrayConstVisitor Visitor, void* Context) = nullptr;
		EContainerOpResult (*VisitMutable)(void* Container, FArrayMutableVisitor Visitor, void* Context) = nullptr;
		EContainerOpResult (*GetConstAt)(const void* Container, uint64 Index, const void** OutElement) = nullptr;
		EContainerOpResult (*GetMutableAt)(void* Container, uint64 Index, void** OutElement) = nullptr;
		EContainerOpResult (*Grow)(void* Container, uint64 Count) = nullptr;
		EContainerOpResult (*Shrink)(void* Container, uint64 Count) = nullptr;
		// Move to the final index, preserving the relative order of intervening elements.
		EContainerOpResult (*MoveElement)(void* Container, uint64 From, uint64 To) = nullptr;

		auto Resize(void* Container, uint64 Count) const -> EContainerOpResult
		{
			if (!Container) return EContainerOpResult::InvalidInput;
			const uint64 Current = Num(Container);
			if (Current == Count) return EContainerOpResult::Success;
			const auto Change = Count > Current ? Grow : Shrink;
			return Change ? Change(Container, Count) : EContainerOpResult::Unsupported;
		}
	};

	// Borrowed until the next structural change. Only the mapped value is writable.
	struct FMutableMapEntry
	{
		const void* Key = nullptr;
		void* Value = nullptr;
	};

	class FMapBinding final : public FContainerBinding
	{
	public:
		template<typename Container>
		static auto Get() -> const FMapBinding*
		{
			static const FMapBinding Binding{std::type_identity<Container>{}};
			return &Binding;
		}

	private:
		friend class FMapProperty;
		template<typename> friend class TScriptMapHelper;

		template<typename K, typename V>
		explicit FMapBinding(std::type_identity<std::unordered_map<K, V>> Type);

		EContainerOpResult (*Reserve)(void* Container, uint64 Count) = nullptr;
		// Native lookup distinguishes exactly the keys distinguished by canonical tokens.
		bool bCanonicalLookup = false;
		EContainerOpResult (*VisitConst)(const void* Container, FMapConstVisitor Visitor, void* Context) = nullptr;
		EContainerOpResult (*VisitMutable)(void* Container, FMapMutableVisitor Visitor, void* Context) = nullptr;
		EContainerOpResult (*Lookup)(const void* Container, const void* Key, const void** OutValue) = nullptr;
		EContainerOpResult (*LookupMutable)(void* Container, const void* Key, FMutableMapEntry& OutEntry) = nullptr;
		EContainerOpResult (*InsertCopy)(void* Container, const void* Key, const void* Value) = nullptr;
		EContainerOpResult (*Remove)(void* Container, const void* Key) = nullptr;
		EContainerOpResult (*RenameKey)(void* Container, const void* OldKey, const void* NewKey) = nullptr;
	};

	namespace Private
	{
		// Standard container copy constructors may be declared even when their
		// elements cannot be copied. Check nested containers before instantiating them.
		template<typename T>
		struct TContainerCopySupported : std::bool_constant<std::is_copy_constructible_v<T>> {};
		template<typename T, typename A>
		struct TContainerCopySupported<std::vector<T, A>> : TContainerCopySupported<T> {};
		template<typename K, typename V, typename H, typename E, typename A>
		struct TContainerCopySupported<std::unordered_map<K, V, H, E, A>>
			: std::bool_constant<TContainerCopySupported<K>::value && TContainerCopySupported<V>::value
				&& std::is_copy_constructible_v<H> && std::is_copy_constructible_v<E>> {};

		template<typename Container>
		auto CopyConstructContainer(void* Destination, const void* Source) -> void
		{
			std::construct_at(static_cast<Container*>(Destination), *static_cast<const Container*>(Source));
		}
		template<typename Container>
		auto CopyAssignContainer(void* Destination, const void* Source) -> void
		{
			if (Destination == Source) return;
			Container Copy(*static_cast<const Container*>(Source));
			static_cast<Container*>(Destination)->swap(Copy);
		}

		template<typename Container>
		auto InitializeContainer(void* Value) -> void { std::construct_at(static_cast<Container*>(Value)); }
		template<typename Container>
		auto DestroyContainer(void* Value) -> void { std::destroy_at(static_cast<Container*>(Value)); }
		template<typename Container>
		auto ContainerNum(const void* Value) -> uint64 { return static_cast<uint64>(static_cast<const Container*>(Value)->size()); }

		template<typename Container>
		auto ReserveContainer(void* Value, uint64 Count) -> EContainerOpResult
		{
			if (!Value || Count > static_cast<uint64>(std::numeric_limits<typename Container::size_type>::max()))
				return EContainerOpResult::InvalidInput;
			try { static_cast<Container*>(Value)->reserve(static_cast<typename Container::size_type>(Count)); }
			catch (const std::bad_alloc&) { return EContainerOpResult::AllocationFailure; }
			catch (...) { return EContainerOpResult::BackendRejected; }
			return EContainerOpResult::Success;
		}

		template<typename Container>
		auto ClearContainer(void* Value) -> EContainerOpResult
		{
			if (!Value) return EContainerOpResult::InvalidInput;
			static_cast<Container*>(Value)->clear();
			return EContainerOpResult::Success;
		}

		template<typename T, typename Allocator>
		struct TVectorOps
		{
			using Container = std::vector<T, Allocator>;

			static auto VisitConst(const void* Value, FArrayConstVisitor Visitor, void* Context) -> EContainerOpResult
			{
				if (!Value || !Visitor) return EContainerOpResult::InvalidInput;
				uint64 Index = 0;
				for (const T& Element : *static_cast<const Container*>(Value))
					if (!Visitor(Context, Index++, std::addressof(Element))) break;
				return EContainerOpResult::Success;
			}
			static auto VisitMutable(void* Value, FArrayMutableVisitor Visitor, void* Context) -> EContainerOpResult
			{
				if (!Value || !Visitor) return EContainerOpResult::InvalidInput;
				uint64 Index = 0;
				for (T& Element : *static_cast<Container*>(Value))
					if (!Visitor(Context, Index++, std::addressof(Element))) break;
				return EContainerOpResult::Success;
			}
			static auto GetConstAt(const void* Value, uint64 Index, const void** OutElement) -> EContainerOpResult
			{
				if (!Value || !OutElement) return EContainerOpResult::InvalidInput;
				const Container& Vector = *static_cast<const Container*>(Value);
				if (Index >= Vector.size()) return EContainerOpResult::OutOfRange;
				*OutElement = std::addressof(Vector[static_cast<typename Container::size_type>(Index)]);
				return EContainerOpResult::Success;
			}
			static auto GetMutableAt(void* Value, uint64 Index, void** OutElement) -> EContainerOpResult
			{
				if (!Value || !OutElement) return EContainerOpResult::InvalidInput;
				Container& Vector = *static_cast<Container*>(Value);
				if (Index >= Vector.size()) return EContainerOpResult::OutOfRange;
				*OutElement = std::addressof(Vector[static_cast<typename Container::size_type>(Index)]);
				return EContainerOpResult::Success;
			}
			static auto MoveElement(void* Value, uint64 From, uint64 To) -> EContainerOpResult
			{
				if (!Value) return EContainerOpResult::InvalidInput;
				auto& Vector = *static_cast<Container*>(Value);
				if (From >= Vector.size() || To >= Vector.size()) return EContainerOpResult::OutOfRange;
				if (From == To) return EContainerOpResult::Success;
				if constexpr (std::is_nothrow_move_constructible_v<T> && std::is_nothrow_move_assignable_v<T>)
				{
					T Element(std::move(Vector[From]));
					while (From != To)
					{
						const auto Next = From < To ? From + 1 : From - 1;
						Vector[From] = std::move(Vector[Next]);
						From = Next;
					}
					Vector[To] = std::move(Element);
				}
				else
				{
					// Copy-only and potentially throwing elements need a strong publication boundary.
					try
					{
						Container Reordered;
						Reordered.reserve(Vector.size());
						for (uint64 Index = 0; Index < Vector.size(); ++Index)
						{
							uint64 Source = Index;
							if (Index == To) Source = From;
							else if (From <= Index && Index < To) ++Source;
							else if (To < Index && Index <= From) --Source;
							Reordered.push_back(Vector[Source]);
						}
						Vector.swap(Reordered);
					}
					catch (const std::bad_alloc&) { return EContainerOpResult::AllocationFailure; }
					catch (...) { return EContainerOpResult::ConstructionFailure; }
				}
				return EContainerOpResult::Success;
			}
			static auto Shrink(void* Value, uint64 Count) -> EContainerOpResult
			{
				if (!Value) return EContainerOpResult::InvalidInput;
				auto& Vector = *static_cast<Container*>(Value);
				if (Count > Vector.size()) return EContainerOpResult::InvalidInput;
				while (Vector.size() > Count) Vector.pop_back();
				return EContainerOpResult::Success;
			}
			static auto Grow(void* Value, uint64 Count) -> EContainerOpResult
			{
				if (!Value || Count > static_cast<uint64>(std::numeric_limits<typename Container::size_type>::max()))
					return EContainerOpResult::InvalidInput;
				Container& Vector = *static_cast<Container*>(Value);
				const auto Target = static_cast<typename Container::size_type>(Count);
				const auto Original = Vector.size();
				if (Target < Original) return EContainerOpResult::InvalidInput;
				try { while (Vector.size() < Target) Vector.emplace_back(); }
				catch (const std::bad_alloc&) { while (Vector.size() > Original) Vector.pop_back(); return EContainerOpResult::AllocationFailure; }
				catch (...) { while (Vector.size() > Original) Vector.pop_back(); return EContainerOpResult::ConstructionFailure; }
				return EContainerOpResult::Success;
			}
		};

		template<typename K, typename V, typename Hash, typename Equal, typename Allocator>
		struct TUnorderedMapOps
		{
			using Container = std::unordered_map<K, V, Hash, Equal, Allocator>;
			static auto VisitConst(const void* Value, FMapConstVisitor Visitor, void* Context) -> EContainerOpResult
			{
				if (!Value || !Visitor) return EContainerOpResult::InvalidInput;
				for (const auto& [Key, Mapped] : *static_cast<const Container*>(Value))
					if (!Visitor(Context, std::addressof(Key), std::addressof(Mapped))) break;
				return EContainerOpResult::Success;
			}
			static auto VisitMutable(void* Value, FMapMutableVisitor Visitor, void* Context) -> EContainerOpResult
			{
				if (!Value || !Visitor) return EContainerOpResult::InvalidInput;
				for (auto& [Key, Mapped] : *static_cast<Container*>(Value))
					if (!Visitor(Context, std::addressof(Key), std::addressof(Mapped))) break;
				return EContainerOpResult::Success;
			}
			static auto Lookup(const void* Value, const void* Key, const void** OutValue) -> EContainerOpResult
			{
				if (!Value || !Key || !OutValue) return EContainerOpResult::InvalidInput;
				const Container& Map = *static_cast<const Container*>(Value);
				const auto It = Map.find(*static_cast<const K*>(Key));
				if (It == Map.end()) return EContainerOpResult::NotFound;
				*OutValue = std::addressof(It->second);
				return EContainerOpResult::Success;
			}
			static auto LookupMutable(void* Value, const void* Key, FMutableMapEntry& OutEntry) -> EContainerOpResult
			{
				if (!Value || !Key) return EContainerOpResult::InvalidInput;
				Container& Map = *static_cast<Container*>(Value);
				const auto It = Map.find(*static_cast<const K*>(Key));
				if (It == Map.end()) return EContainerOpResult::NotFound;
				OutEntry = {std::addressof(It->first), std::addressof(It->second)};
				return EContainerOpResult::Success;
			}
			static auto InsertCopy(void* Value, const void* Key, const void* Mapped) -> EContainerOpResult
				requires TContainerCopySupported<K>::value && TContainerCopySupported<V>::value
			{
				if (!Value || !Key || !Mapped) return EContainerOpResult::InvalidInput;
				try
				{
					const auto [It, bInserted] = static_cast<Container*>(Value)->emplace(*static_cast<const K*>(Key), *static_cast<const V*>(Mapped));
					(void)It;
					return bInserted ? EContainerOpResult::Success : EContainerOpResult::DuplicateKey;
				}
				catch (const std::bad_alloc&) { return EContainerOpResult::AllocationFailure; }
				catch (...) { return EContainerOpResult::ConstructionFailure; }
			}
			static auto Remove(void* Value, const void* Key) -> EContainerOpResult
			{
				if (!Value || !Key) return EContainerOpResult::InvalidInput;
				return static_cast<Container*>(Value)->erase(*static_cast<const K*>(Key)) == 1
					? EContainerOpResult::Success : EContainerOpResult::NotFound;
			}
			static auto RenameKey(void* Value, const void* OldKey, const void* NewKey) -> EContainerOpResult
				requires TContainerCopySupported<K>::value && TContainerCopySupported<V>::value
			{
				if (!Value || !OldKey || !NewKey) return EContainerOpResult::InvalidInput;
				Container& Map = *static_cast<Container*>(Value);
				const K& Old = *static_cast<const K*>(OldKey);
				const K& New = *static_cast<const K*>(NewKey);
				const auto OldIt = Map.find(Old);
				if (OldIt == Map.end()) return EContainerOpResult::NotFound;
				if (Map.key_eq()(Old, New)) return EContainerOpResult::EquivalentKey;
				if (Map.find(New) != Map.end()) return EContainerOpResult::DuplicateKey;
				try
				{
					const auto [NewIt, bInserted] = Map.emplace(New, OldIt->second);
					if (!bInserted) return EContainerOpResult::DuplicateKey;
					(void)NewIt;
					// Insertion may rehash the map. References survive a rehash, iterators do not.
					Map.erase(Old);
					return EContainerOpResult::Success;
				}
				catch (const std::bad_alloc&) { return EContainerOpResult::AllocationFailure; }
				catch (...) { return EContainerOpResult::ConstructionFailure; }
			}
		};
	}

	template<typename Container>
	FContainerBinding::FContainerBinding(std::type_identity<Container>)
	{
		ValueSize = sizeof(Container);
		ValueAlignment = alignof(Container);
		DefaultConstruct = &Private::InitializeContainer<Container>;
		Destroy = &Private::DestroyContainer<Container>;
		Num = &Private::ContainerNum<Container>;
		Clear = &Private::ClearContainer<Container>;
		if constexpr (Private::TContainerCopySupported<Container>::value)
			CopyConstruct = &Private::CopyConstructContainer<Container>;
		if constexpr (noexcept(std::declval<Container&>().swap(std::declval<Container&>())))
		{
			if constexpr (Private::TContainerCopySupported<Container>::value)
				CopyAssign = &Private::CopyAssignContainer<Container>;
			Commit = [](void* Destination, void* Detached) {
				if (!Destination || !Detached) return EContainerOpResult::InvalidInput;
				static_cast<Container*>(Destination)->swap(*static_cast<Container*>(Detached));
				return EContainerOpResult::Success;
			};
		}
	}

	template<typename T>
	FArrayBinding::FArrayBinding(std::type_identity<std::vector<T>> Type)
		: FContainerBinding(Type)
	{
		using Adapter = Private::TVectorOps<T, std::allocator<T>>;
		VisitConst = &Adapter::VisitConst;
		VisitMutable = &Adapter::VisitMutable;
		GetConstAt = &Adapter::GetConstAt;
		GetMutableAt = &Adapter::GetMutableAt;
		Shrink = &Adapter::Shrink;
		if constexpr (std::is_default_constructible_v<T> && (std::is_move_constructible_v<T> || std::is_copy_constructible_v<T>))
			Grow = &Adapter::Grow;
		if constexpr ((std::is_nothrow_move_constructible_v<T> && std::is_nothrow_move_assignable_v<T>)
			|| Private::TContainerCopySupported<std::vector<T>>::value)
			MoveElement = &Adapter::MoveElement;
	}

	template<typename Container>
	auto ResolveArrayBinding() -> const FArrayBinding* { return FArrayBinding::Get<Container>(); }

	template<typename K, typename V>
	FMapBinding::FMapBinding(std::type_identity<std::unordered_map<K, V>> Type)
		: FContainerBinding(Type)
	{
		using Adapter = Private::TUnorderedMapOps<K, V, std::hash<K>, std::equal_to<K>, std::allocator<std::pair<const K, V>>>;
		bCanonicalLookup = std::is_integral_v<K> || std::is_same_v<K, std::string>;
		VisitConst = &Adapter::VisitConst;
		VisitMutable = &Adapter::VisitMutable;
		Lookup = &Adapter::Lookup;
		LookupMutable = &Adapter::LookupMutable;
		Reserve = &Private::ReserveContainer<std::unordered_map<K, V>>;
		if constexpr (Private::TContainerCopySupported<K>::value && Private::TContainerCopySupported<V>::value)
		{
			InsertCopy = &Adapter::InsertCopy;
			RenameKey = &Adapter::RenameKey;
		}
		Remove = &Adapter::Remove;
	}

	template<typename Container>
	auto ResolveMapBinding() -> const FMapBinding* { return FMapBinding::Get<Container>(); }
}
