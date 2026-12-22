#pragma once

#include "CoreMinimal.h"

#include "DObject/ObjectPointerCast.h"
#include "DObject/Object.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/ObjectKey.h"

namespace Durin
{
	// GC traces enumerated storage. Other copies borrow the object's lifetime.
	class FObjectPtr
	{
	public:
		FObjectPtr() = default;
		FObjectPtr(std::nullptr_t) {}
		explicit FObjectPtr(DObject* InObject) { SetObject(InObject); }
		FObjectPtr(const FObjectPtr& Other) : FObjectPtr(Other.Object) {}
		auto operator=(const FObjectPtr& Other) -> FObjectPtr&
		{
			SetObject(Other.Object);
			return *this;
		}

		auto Get() const -> DObject* { return Object; }
		auto SetObject(DObject* InObject) -> void
		{
			Object = InObject;
			if (Object && IsIncrementalReachabilityAnalysisPending()) Object->MarkAsReachable();
		}
		auto IsValid() const -> bool { return Object && !Object->IsPendingKill(); }
		auto Reset() -> void { Object = nullptr; }
		explicit operator bool() const { return Object != nullptr; }

	private:
		DObject* Object = nullptr;
	};

	// Provides typed access over FObjectPtr while supporting forward-declared DObject types.
	template<typename T>
	class TObjectPtr
	{
	public:
		TObjectPtr() = default;
		TObjectPtr(std::nullptr_t) {}
		TObjectPtr(T* InObject) : ObjectPtr(Private::ToDObject(InObject)) {}

		auto Get() const -> T* { return Private::FromDObject<T>(ObjectPtr.Get()); }
		auto Reset() -> void { ObjectPtr.Reset(); }
		auto IsValid() const -> bool { return ObjectPtr.IsValid(); }

		auto operator=(std::nullptr_t) -> TObjectPtr&
		{
			ObjectPtr.Reset();
			return *this;
		}

		auto operator=(T* InObject) -> TObjectPtr&
		{
			ObjectPtr.SetObject(Private::ToDObject(InObject));
			return *this;
		}

		auto operator->() const -> T* { return Get(); }
		auto operator*() const -> T& { return *Get(); }
		operator T*() const { return Get(); }
		explicit operator bool() const { return Get() != nullptr; }

	private:
		FObjectPtr ObjectPtr;
	};
}
