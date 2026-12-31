#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	// Copy construction targets raw storage. Assignment targets a live value.
	struct FValueOps
	{
		using FDefaultConstruct = void (*)(void* Destination);
		using FDestroy = void (*)(void* Value);
		using FCopyConstruct = void (*)(void* Destination, const void* Source);
		using FCopyAssign = void (*)(void* Destination, const void* Source);

		FDefaultConstruct DefaultConstruct = nullptr;
		FDestroy Destroy = nullptr;
		FCopyConstruct CopyConstruct = nullptr;
		FCopyAssign CopyAssign = nullptr;
		bool bIsTriviallyDestructible = false;

		auto CanDestroy() const -> bool { return bIsTriviallyDestructible || Destroy; }
	};

	// Struct layout lives on DStruct. Other native types carry layout with their operations.
	struct FStorageOps : FValueOps
	{
		uint32 ValueSize = 0;
		uint32 ValueAlignment = 0;

		auto HasValidStorage() const -> bool
		{
			return ValueSize && std::has_single_bit(ValueAlignment) && DefaultConstruct && CanDestroy();
		}
	};

	template<typename T>
	inline constexpr FStorageOps TNativeValueOps = {
		{
			[](void* P) { std::construct_at(static_cast<T*>(P)); },
			[](void* P) { std::destroy_at(static_cast<T*>(P)); },
			[](void* D, const void* S) { std::construct_at(static_cast<T*>(D), *static_cast<const T*>(S)); },
			[](void* D, const void* S) { *static_cast<T*>(D) = *static_cast<const T*>(S); }
		},
		sizeof(T), alignof(T)
	};
}
