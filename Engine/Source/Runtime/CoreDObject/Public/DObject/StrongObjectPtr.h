#pragma once

#include "CoreMinimal.h"

#include "DObject/DObjectFwd.h"
#include "DObject/Object.h"
#include "DObject/ObjectPointerCast.h"

namespace Durin
{
	class FObjectKey;

	namespace Private
	{
		COREDOBJECT_API auto ReleaseDObject(const DObject* Object) -> void;
		COREDOBJECT_API auto CanAcquireStrongReference(const DObject* Object) -> bool;
		COREDOBJECT_API auto GetStrongObjectReferenceCount(FObjectKey Handle) -> uint32;
	}

	// Native owners pin the allocation. Logical validity is independent of ownership.
	template<typename T, typename ReferencerNameProvider>
	class TStrongObjectPtr
	{
	public:
		using ElementType = T;

		TStrongObjectPtr(std::nullptr_t = nullptr) noexcept {}
		explicit TStrongObjectPtr(T* InObject) { Reset(InObject); }
		~TStrongObjectPtr() { Reset(); }

		TStrongObjectPtr(const TStrongObjectPtr& Other) { CopyFrom(Other.Object); }
		auto operator=(const TStrongObjectPtr& Other) -> TStrongObjectPtr&
		{
			CopyFrom(Other.Object);
			return *this;
		}

		template<typename U, typename Provider> requires std::is_convertible_v<U*, T*>
		TStrongObjectPtr(const TStrongObjectPtr<U, Provider>& Other) { CopyFrom(Other.Object); }

		template<typename U, typename Provider> requires std::is_convertible_v<U*, T*>
		auto operator=(const TStrongObjectPtr<U, Provider>& Other) -> TStrongObjectPtr&
		{
			CopyFrom(Other.Object);
			return *this;
		}

		TStrongObjectPtr(TStrongObjectPtr&& Other) noexcept : Object(std::exchange(Other.Object, nullptr)) {}
		auto operator=(TStrongObjectPtr&& Other) noexcept -> TStrongObjectPtr&
		{
			if (this != &Other)
			{
				Reset();
				Object = std::exchange(Other.Object, nullptr);
			}
			return *this;
		}

		[[nodiscard]] auto Get() const -> T* { return Private::FromDObject<T>(const_cast<DObject*>(Object)); }
		[[nodiscard]] auto IsValid() const -> bool { return Object != nullptr; }
		explicit operator bool() const { return IsValid(); }
		auto operator->() const -> T* { check(IsValid()); return Get(); }
		auto operator*() const -> T& { check(IsValid()); return *Get(); }

		auto Reset() -> void
		{
			if (Object) Private::ReleaseDObject(std::exchange(Object, nullptr));
		}

		auto Reset(T* InObject) -> void
		{
			const DObject* Next = Private::ToDObject(InObject);
			if (Object == Next) return;
			CopyFrom(Next && Private::CanAcquireStrongReference(Next) ? Next : nullptr);
		}

		friend auto operator==(const TStrongObjectPtr&, const TStrongObjectPtr&) -> bool = default;
		friend auto operator==(const TStrongObjectPtr& Owner, std::nullptr_t) -> bool { return !Owner; }
		template<typename U, typename Provider> requires requires(T* A, U* B) { A == B; }
		auto operator==(const TStrongObjectPtr<U, Provider>& Other) const -> bool { return Object == Other.Object; }
		friend auto GetTypeHash(const TStrongObjectPtr& Owner) { return std::hash<const DObject*>{}(Owner.Object); }

	private:
		template<typename, typename> friend class TStrongObjectPtr;

		// An existing owner may be copied even after logical retirement.
		auto CopyFrom(const DObject* Other) -> void
		{
			if (Object == Other) return;
			Reset();
			if (Other) Other->AddRef();
			Object = Other;
		}

		const DObject* Object = nullptr;
	};
}
