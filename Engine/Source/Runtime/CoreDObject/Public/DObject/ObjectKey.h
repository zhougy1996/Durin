#pragma once

#include "CoreMinimal.h"

#include "DObject/ObjectPointerCast.h"
#include "DObject/Object.h"

namespace Durin
{
	class FArchive;
	// Process-local identity, independent of pointer representation and liveness.
	// Capture/resolve on the game thread; independent copies may be compared on workers.
	// Never serialize this identity into an asset or package.
	class FObjectKey
	{
	public:
		FObjectKey() = default;
		FObjectKey(std::nullptr_t) {}
		COREDOBJECT_API explicit FObjectKey(const DObject* Object);
		auto IsNull() const -> bool { return ObjectIndex == std::numeric_limits<uint32>::max(); }
		COREDOBJECT_API auto ResolveObjectPtr() const -> DObject*;
		// Process-local snapshots and duplication only. Never persist a key.
		COREDOBJECT_API auto SerializeForSnapshot(FArchive& Archive) -> void;
		auto GetHash() const noexcept -> size_t
		{
			return std::hash<uint64>{}((static_cast<uint64>(ObjectIndex) << 32) | ObjectSerialNumber);
		}
		friend auto operator<=>(const FObjectKey&, const FObjectKey&) = default;

	private:
		uint32 ObjectIndex = std::numeric_limits<uint32>::max();
		uint32 ObjectSerialNumber = 0;
		friend class FDObjectArray;
		friend class FWeakObjectPtr;
	};

	static_assert(sizeof(FObjectKey) == sizeof(uint64));
	static_assert(std::is_trivially_copyable_v<FObjectKey>);

	struct FObjectKeyHash
	{
		auto operator()(const FObjectKey& Key) const noexcept -> size_t { return Key.GetHash(); }
	};

	template<typename T>
	class TObjectKey
	{
	public:
		TObjectKey() = default;
		TObjectKey(std::nullptr_t) {}
		explicit TObjectKey(const T* Object) : Key(Private::ToDObject(Object)) {}
		explicit TObjectKey(FObjectKey InKey) : Key(InKey) {}
		auto GetKey() const -> FObjectKey { return Key; }
		auto IsNull() const -> bool { return Key.IsNull(); }
		auto GetHash() const noexcept -> size_t { return Key.GetHash(); }
		auto ResolveObjectPtr() const -> T* { return Private::FromDObject<T>(Key.ResolveObjectPtr()); }
		friend auto operator<=>(const TObjectKey&, const TObjectKey&) = default;
	private:
		FObjectKey Key;
	};
}

template<> struct std::hash<Durin::FObjectKey> : Durin::FObjectKeyHash {};
template<typename T> struct std::hash<Durin::TObjectKey<T>>
{
	auto operator()(const Durin::TObjectKey<T>& Key) const noexcept -> size_t { return Key.GetHash(); }
};
