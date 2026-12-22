#pragma once

#include "CoreMinimal.h"

namespace Durin
{
	class DObject;

	namespace Private
	{
		template<typename T>
		using TDObjectPointer = std::conditional_t<std::is_const_v<T>, const DObject*, DObject*>;

		// Complete types need base adjustment. Forward declarations require a zero-offset DObject base.
		template<typename T>
		auto ToDObject(T* Object) -> TDObjectPointer<T>
		{
			if constexpr (requires { sizeof(T); })
			{
				static_assert(std::is_base_of_v<DObject, T>);
				return Object;
			}
			else return reinterpret_cast<TDObjectPointer<T>>(Object);
		}

		template<typename T>
		auto FromDObject(DObject* Object) -> T*
		{
			if constexpr (requires { sizeof(T); })
			{
				static_assert(std::is_base_of_v<DObject, T>);
				return static_cast<T*>(Object);
			}
			else return reinterpret_cast<T*>(Object);
		}
	}
}
