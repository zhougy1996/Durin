#pragma once

#include "Misc/CoreStd.h"

#include "CoreAPI.h"
#include "Misc/CoreTypes.h"

namespace Durin
{
	// Identifies one delegate binding without owning the bound callable.
	class FDelegateHandle
	{
	public:
		FDelegateHandle() = default;

		CORE_API static auto GenerateNewHandle() -> FDelegateHandle;

		auto IsValid() const -> bool { return Id != 0; }
		auto Reset() -> void { Id = 0; }
		auto GetId() const -> uint64 { return Id; }

		auto operator==(const FDelegateHandle& Other) const -> bool = default;

	private:
		explicit FDelegateHandle(uint64 InId)
			: Id(InId)
		{
		}

		uint64 Id = 0;
	};

	enum class EDelegateThreadSafety : uint8
	{
		NotThreadSafe,
		ThreadSafe
	};

	namespace Private
	{
		class FDelegateNullMutex
		{
		public:
			auto lock() -> void {}
			auto unlock() -> void {}
		};

		template<EDelegateThreadSafety ThreadSafety>
		using TDelegateMutex = std::conditional_t<ThreadSafety == EDelegateThreadSafety::ThreadSafe, std::mutex, FDelegateNullMutex>;

		[[noreturn]] CORE_API auto ReportUnboundDelegateExecution() -> void;

		template<typename Signature>
		struct TIsValidMulticastSignature : std::false_type
		{
		};

		template<typename... Args>
		struct TIsValidMulticastSignature<void(Args...)>
			: std::bool_constant<((std::is_lvalue_reference_v<Args> || (!std::is_reference_v<Args> && std::is_copy_constructible_v<Args>)) && ...)>
		{
		};

		template<typename Signature>
		inline constexpr bool TIsValidMulticastSignatureV = TIsValidMulticastSignature<Signature>::value;

		template<typename Signature>
		struct TDelegateBinding;

		template<typename ReturnType, typename... Args>
		struct TDelegateBinding<ReturnType(Args...)>
		{
			using FCallback = std::function<ReturnType(Args...)>;

			FCallback Callback;
			// A weak binding stores a raw invocation target, while this owner pins it for the entire call.
			std::function<std::shared_ptr<const void>()> PinLifetime;
			const void* Object = nullptr;
			bool bIsWeak = false;

			auto IsBound() const -> bool
			{
				if (!Callback)
				{
					return false;
				}
				return !bIsWeak || static_cast<bool>(PinLifetime());
			}

			auto Pin() const -> std::shared_ptr<const void>
			{
				return bIsWeak ? PinLifetime() : std::shared_ptr<const void>{};
			}

			template<typename Callable>
		static auto Create(Callable&& InCallable, const void* InObject = nullptr) -> TDelegateBinding
		{
				TDelegateBinding Binding;
				Binding.Callback = FCallback(std::forward<Callable>(InCallable));
				Binding.Object = InObject;
				return Binding;
		}

			template<typename T, typename MethodType>
		static auto CreateWeak(std::weak_ptr<T> InInstance, MethodType InMethod) -> TDelegateBinding
		{
				const std::shared_ptr<T> Instance = InInstance.lock();
				T* Object = Instance.get();

				TDelegateBinding Binding;
				Binding.Callback = [Object, InMethod](Args... InArgs) -> ReturnType {
					if constexpr (std::is_void_v<ReturnType>)
					{
						(Object->*InMethod)(std::forward<Args>(InArgs)...);
					}
					else
					{
						return (Object->*InMethod)(std::forward<Args>(InArgs)...);
					}
				};
				Binding.PinLifetime = [WeakInstance = std::move(InInstance)]() -> std::shared_ptr<const void> {
					return WeakInstance.lock();
				};
				Binding.Object = Object;
				Binding.bIsWeak = true;
				return Binding;
		}
		};
	}

	template<typename Signature, EDelegateThreadSafety ThreadSafety = EDelegateThreadSafety::NotThreadSafe>
	class TDelegate;

	// Owns at most one callable with optional weak-instance lifetime tracking.
	template<typename ReturnType, EDelegateThreadSafety ThreadSafety, typename... Args>
	class TDelegate<ReturnType(Args...), ThreadSafety>
	{
	public:
		using FCallback = std::function<ReturnType(Args...)>;

		TDelegate() = default;

		TDelegate(const TDelegate& Other)
		{
			std::lock_guard Lock(Other.Mutex);
			Binding = Other.Binding;
		}

		TDelegate(TDelegate&& Other) noexcept
		{
			std::lock_guard Lock(Other.Mutex);
			Binding = std::move(Other.Binding);
			Other.Binding = {};
		}

		auto operator=(const TDelegate& Other) -> TDelegate&
		{
			if (this == &Other)
			{
				return *this;
			}

			FBinding NewBinding;
			{
				std::lock_guard Lock(Other.Mutex);
				NewBinding = Other.Binding;
			}
			{
				std::lock_guard Lock(Mutex);
				Binding = std::move(NewBinding);
			}
			return *this;
		}

		auto operator=(TDelegate&& Other) noexcept -> TDelegate&
		{
			if (this == &Other)
			{
				return *this;
			}

			FBinding NewBinding;
			{
				std::lock_guard Lock(Other.Mutex);
				NewBinding = std::move(Other.Binding);
				Other.Binding = {};
			}
			{
				std::lock_guard Lock(Mutex);
				Binding = std::move(NewBinding);
			}
			return *this;
		}

		auto BindStatic(ReturnType (*InFunction)(Args...)) -> void
		{
			SetBinding(FBinding::Create(InFunction));
		}

		template<typename T>
		auto BindRaw(T* InInstance, ReturnType (T::*InMethod)(Args...)) -> void
		{
			SetBinding(FBinding::Create(
				[InInstance, InMethod](Args... InArgs) -> ReturnType {
					if constexpr (std::is_void_v<ReturnType>)
					{
						(InInstance->*InMethod)(std::forward<Args>(InArgs)...);
					}
					else
					{
						return (InInstance->*InMethod)(std::forward<Args>(InArgs)...);
					}
				},
				InInstance
			));
		}

		template<typename T>
		auto BindRaw(const T* InInstance, ReturnType (T::*InMethod)(Args...) const) -> void
		{
			SetBinding(FBinding::Create(
				[InInstance, InMethod](Args... InArgs) -> ReturnType {
					if constexpr (std::is_void_v<ReturnType>)
					{
						(InInstance->*InMethod)(std::forward<Args>(InArgs)...);
					}
					else
					{
						return (InInstance->*InMethod)(std::forward<Args>(InArgs)...);
					}
				},
				InInstance
			));
		}

		template<typename T>
		auto BindSP(std::weak_ptr<T> InInstance, ReturnType (T::*InMethod)(Args...)) -> void
		{
			SetBinding(FBinding::CreateWeak(std::move(InInstance), InMethod));
		}

		template<typename T>
		auto BindSP(const std::shared_ptr<T>& InInstance, ReturnType (T::*InMethod)(Args...)) -> void
		{
			BindSP(std::weak_ptr<T>(InInstance), InMethod);
		}

		template<typename T>
		auto BindSP(std::weak_ptr<T> InInstance, ReturnType (T::*InMethod)(Args...) const) -> void
		{
			SetBinding(FBinding::CreateWeak(std::move(InInstance), InMethod));
		}

		template<typename T>
		auto BindSP(const std::shared_ptr<T>& InInstance, ReturnType (T::*InMethod)(Args...) const) -> void
		{
			BindSP(std::weak_ptr<T>(InInstance), InMethod);
		}

		template<typename Callable>
		auto BindLambda(Callable&& InCallable) -> void
		{
			SetBinding(FBinding::Create(std::forward<Callable>(InCallable)));
		}

		auto Unbind() -> void
		{
			std::lock_guard Lock(Mutex);
			Binding = {};
		}

		auto IsBound() const -> bool
		{
			const FBinding Snapshot = GetBindingSnapshot();
			return Snapshot.IsBound();
		}

		auto Execute(Args... InArgs) const -> ReturnType
		{
			const FBinding Snapshot = GetBindingSnapshot();
			const std::shared_ptr<const void> Lifetime = Snapshot.Pin();
			if (!Snapshot.Callback || (Snapshot.bIsWeak && !Lifetime))
			{
				Private::ReportUnboundDelegateExecution();
			}

			if constexpr (std::is_void_v<ReturnType>)
			{
				Snapshot.Callback(std::forward<Args>(InArgs)...);
			}
			else
			{
				return Snapshot.Callback(std::forward<Args>(InArgs)...);
			}
		}

		auto ExecuteIfBound(Args... InArgs) const -> bool requires std::is_void_v<ReturnType>
		{
			const FBinding Snapshot = GetBindingSnapshot();
			const std::shared_ptr<const void> Lifetime = Snapshot.Pin();
			if (!Snapshot.Callback || (Snapshot.bIsWeak && !Lifetime))
			{
				return false;
			}

			Snapshot.Callback(std::forward<Args>(InArgs)...);
			return true;
		}

	private:
		using FBinding = Private::TDelegateBinding<ReturnType(Args...)>;
		using FMutex = Private::TDelegateMutex<ThreadSafety>;

		auto SetBinding(FBinding InBinding) -> void
		{
			std::lock_guard Lock(Mutex);
			Binding = std::move(InBinding);
		}

		auto GetBindingSnapshot() const -> FBinding
		{
			std::lock_guard Lock(Mutex);
			return Binding;
		}

		FBinding Binding;
		mutable FMutex Mutex;
	};

	// Listener order is unspecified. Each broadcast considers its initial bindings at most once.
	// Nested broadcasts see current membership. Removal skips pending calls but does not join in-flight calls.
	template<typename Signature, EDelegateThreadSafety ThreadSafety = EDelegateThreadSafety::NotThreadSafe>
	class TMulticastDelegate
	{
		static_assert(Private::TIsValidMulticastSignatureV<Signature>, "Multicast delegates require a void signature and copyable by-value parameters");
	};

	template<EDelegateThreadSafety ThreadSafety, typename... Args>
	class TMulticastDelegate<void(Args...), ThreadSafety>
	{
		static_assert(Private::TIsValidMulticastSignatureV<void(Args...)>, "Multicast delegates do not support rvalue-reference or move-only by-value parameters");

	public:
		using FCallback = std::function<void(Args...)>;

		TMulticastDelegate() = default;
		TMulticastDelegate(const TMulticastDelegate&) = delete;
		auto operator=(const TMulticastDelegate&) -> TMulticastDelegate& = delete;

		TMulticastDelegate(TMulticastDelegate&& Other) noexcept
		{
			std::lock_guard Lock(Other.Mutex);
			Listeners = std::move(Other.Listeners);
		}

		auto operator=(TMulticastDelegate&& Other) noexcept -> TMulticastDelegate&
		{
			if (this == &Other)
			{
				return *this;
			}

			std::shared_ptr<FList> NewListeners;
			{
				std::lock_guard Lock(Other.Mutex);
				NewListeners = std::move(Other.Listeners);
			}
			{
				std::lock_guard Lock(Mutex);
				Listeners = std::move(NewListeners);
			}
			return *this;
		}

		auto AddStatic(void (*InFunction)(Args...)) -> FDelegateHandle
		{
			return AddBinding(FBinding::Create(InFunction));
		}

		template<typename T>
		auto AddRaw(T* InInstance, void (T::*InMethod)(Args...)) -> FDelegateHandle
		{
			return AddBinding(FBinding::Create(
				[InInstance, InMethod](Args... InArgs) {
					(InInstance->*InMethod)(std::forward<Args>(InArgs)...);
				},
				InInstance
			));
		}

		template<typename T>
		auto AddRaw(const T* InInstance, void (T::*InMethod)(Args...) const) -> FDelegateHandle
		{
			return AddBinding(FBinding::Create(
				[InInstance, InMethod](Args... InArgs) {
					(InInstance->*InMethod)(std::forward<Args>(InArgs)...);
				},
				InInstance
			));
		}

		template<typename T>
		auto AddSP(std::weak_ptr<T> InInstance, void (T::*InMethod)(Args...)) -> FDelegateHandle
		{
			return AddBinding(FBinding::CreateWeak(std::move(InInstance), InMethod));
		}

		template<typename T>
		auto AddSP(const std::shared_ptr<T>& InInstance, void (T::*InMethod)(Args...)) -> FDelegateHandle
		{
			return AddSP(std::weak_ptr<T>(InInstance), InMethod);
		}

		template<typename T>
		auto AddSP(std::weak_ptr<T> InInstance, void (T::*InMethod)(Args...) const) -> FDelegateHandle
		{
			return AddBinding(FBinding::CreateWeak(std::move(InInstance), InMethod));
		}

		template<typename T>
		auto AddSP(const std::shared_ptr<T>& InInstance, void (T::*InMethod)(Args...) const) -> FDelegateHandle
		{
			return AddSP(std::weak_ptr<T>(InInstance), InMethod);
		}

		template<typename Callable>
		auto AddLambda(Callable&& InCallable) -> FDelegateHandle
		{
			return AddBinding(FBinding::Create(std::forward<Callable>(InCallable)));
		}

		auto Remove(const FDelegateHandle& Handle) -> bool
		{
			return Handle.IsValid() && RemoveIf([&](const FListener& Entry) { return Entry.Handle == Handle; }) != 0;
		}

		template<typename T>
		auto RemoveAll(const T* InInstance) -> size_t
		{
			return RemoveIf([&](const FListener& Entry) { return Entry.Binding.Object == InInstance; });
		}

		auto Clear() -> void
		{
			std::shared_ptr<FList> Removed;
			std::lock_guard Lock(Mutex);
			Removed = std::move(Listeners);
		}

		auto IsBound() const -> bool
		{
			std::lock_guard Lock(Mutex);
			return Listeners && std::ranges::any_of(Listeners->Entries, [](const FListener& Entry) {
				return Entry.Binding.IsBound();
			});
		}

		auto Broadcast(Args... InArgs) -> void
		{
			std::shared_ptr<FList> List;
			size_t Remaining;
			{
				std::lock_guard Lock(Mutex);
				if (!Listeners) return;
				List = Listeners;
				Remaining = List->Entries.size();
			}

			// Walk the initial range backwards. Never keep a vector reference across user code.
			while (Remaining)
			{
				FCallback Callback;
				std::shared_ptr<const void> Lifetime;
				{
					std::lock_guard Lock(Mutex);
					if (List != Listeners) return;
					auto& Entry = List->Entries[--Remaining];
					if (!Entry.Handle.IsValid()) continue;
					Lifetime = Entry.Binding.Pin();
					if (Entry.Binding.bIsWeak && !Lifetime)
					{
						List->Remove(Entry);
						continue;
					}
					Callback = Entry.Binding.Callback;
				}
				if (Callback) Callback(InArgs...);
			}
			std::lock_guard Lock(Mutex);
			if (List == Listeners)
			{
				List.reset();
				Compact();
			}
		}

	private:
		using FBinding = Private::TDelegateBinding<void(Args...)>;
		using FMutex = Private::TDelegateMutex<ThreadSafety>;

		struct FListener
		{
			FDelegateHandle Handle;
			FBinding Binding;
		};

		struct FList
		{
			std::vector<FListener> Entries;
			bool NeedsCompaction = false;

			auto Remove(FListener& Entry) -> void
			{
				Entry = {};
				NeedsCompaction = true;
			}
		};

		auto AddBinding(FBinding InBinding) -> FDelegateHandle
		{
			const auto Handle = FDelegateHandle::GenerateNewHandle();
			std::lock_guard Lock(Mutex);
			if (!Listeners) Listeners = std::make_shared<FList>();
			Listeners->Entries.push_back({Handle, std::move(InBinding)});
			return Handle;
		}

		auto RemoveIf(auto Matches) -> size_t
		{
			std::lock_guard Lock(Mutex);
			if (!Listeners) return 0;
			size_t Removed = 0;
			for (auto& Entry : Listeners->Entries)
			{
				if (!Entry.Handle.IsValid() || !Matches(Entry)) continue;
				Listeners->Remove(Entry);
				++Removed;
			}
			Compact();
			return Removed;
		}

		auto Compact() -> void
		{
			// Each active broadcast holds one reference and relies on stable indices.
			if (!Listeners->NeedsCompaction || Listeners.use_count() != 1) return;
			std::erase_if(Listeners->Entries, [](const FListener& Entry) { return !Entry.Handle.IsValid(); });
			Listeners->NeedsCompaction = false;
		}

		std::shared_ptr<FList> Listeners;
		mutable FMutex Mutex;
	};

	template<typename Signature>
	using TThreadSafeDelegate = TDelegate<Signature, EDelegateThreadSafety::ThreadSafe>;

	template<typename Signature>
	using TThreadSafeMulticastDelegate = TMulticastDelegate<Signature, EDelegateThreadSafety::ThreadSafe>;
}

#define DURIN_DECLARE_DELEGATE(ThreadSafety, DelegateName, ReturnType, ...) \
	using DelegateName = Durin::TDelegate<ReturnType(__VA_ARGS__), ThreadSafety>;

#define DURIN_DECLARE_MULTICAST_DELEGATE(ThreadSafety, DelegateName, ...) \
	using DelegateName = Durin::TMulticastDelegate<void(__VA_ARGS__), ThreadSafety>;

#define DECLARE_DELEGATE(DelegateName) \
	DURIN_DECLARE_DELEGATE(Durin::EDelegateThreadSafety::NotThreadSafe, DelegateName, void)
#define DECLARE_DELEGATE_OneParam(DelegateName, Param1Type) \
	DURIN_DECLARE_DELEGATE(Durin::EDelegateThreadSafety::NotThreadSafe, DelegateName, void, Param1Type)
#define DECLARE_DELEGATE_TwoParams(DelegateName, Param1Type, Param2Type) \
	DURIN_DECLARE_DELEGATE(Durin::EDelegateThreadSafety::NotThreadSafe, DelegateName, void, Param1Type, Param2Type)
#define DECLARE_DELEGATE_ThreeParams(DelegateName, Param1Type, Param2Type, Param3Type) \
	DURIN_DECLARE_DELEGATE(Durin::EDelegateThreadSafety::NotThreadSafe, DelegateName, void, Param1Type, Param2Type, Param3Type)

#define DECLARE_DELEGATE_RetVal(ReturnType, DelegateName) \
	DURIN_DECLARE_DELEGATE(Durin::EDelegateThreadSafety::NotThreadSafe, DelegateName, ReturnType)
#define DECLARE_DELEGATE_RetVal_OneParam(ReturnType, DelegateName, Param1Type) \
	DURIN_DECLARE_DELEGATE(Durin::EDelegateThreadSafety::NotThreadSafe, DelegateName, ReturnType, Param1Type)
#define DECLARE_DELEGATE_RetVal_TwoParams(ReturnType, DelegateName, Param1Type, Param2Type) \
	DURIN_DECLARE_DELEGATE(Durin::EDelegateThreadSafety::NotThreadSafe, DelegateName, ReturnType, Param1Type, Param2Type)
#define DECLARE_DELEGATE_RetVal_ThreeParams(ReturnType, DelegateName, Param1Type, Param2Type, Param3Type) \
	DURIN_DECLARE_DELEGATE(Durin::EDelegateThreadSafety::NotThreadSafe, DelegateName, ReturnType, Param1Type, Param2Type, Param3Type)

#define DECLARE_MULTICAST_DELEGATE(DelegateName) \
	DURIN_DECLARE_MULTICAST_DELEGATE(Durin::EDelegateThreadSafety::NotThreadSafe, DelegateName)
#define DECLARE_MULTICAST_DELEGATE_OneParam(DelegateName, Param1Type) \
	DURIN_DECLARE_MULTICAST_DELEGATE(Durin::EDelegateThreadSafety::NotThreadSafe, DelegateName, Param1Type)
#define DECLARE_MULTICAST_DELEGATE_TwoParams(DelegateName, Param1Type, Param2Type) \
	DURIN_DECLARE_MULTICAST_DELEGATE(Durin::EDelegateThreadSafety::NotThreadSafe, DelegateName, Param1Type, Param2Type)
#define DECLARE_MULTICAST_DELEGATE_ThreeParams(DelegateName, Param1Type, Param2Type, Param3Type) \
	DURIN_DECLARE_MULTICAST_DELEGATE(Durin::EDelegateThreadSafety::NotThreadSafe, DelegateName, Param1Type, Param2Type, Param3Type)

#define DECLARE_TS_DELEGATE(DelegateName) \
	DURIN_DECLARE_DELEGATE(Durin::EDelegateThreadSafety::ThreadSafe, DelegateName, void)
#define DECLARE_TS_DELEGATE_OneParam(DelegateName, Param1Type) \
	DURIN_DECLARE_DELEGATE(Durin::EDelegateThreadSafety::ThreadSafe, DelegateName, void, Param1Type)
#define DECLARE_TS_DELEGATE_TwoParams(DelegateName, Param1Type, Param2Type) \
	DURIN_DECLARE_DELEGATE(Durin::EDelegateThreadSafety::ThreadSafe, DelegateName, void, Param1Type, Param2Type)
#define DECLARE_TS_DELEGATE_ThreeParams(DelegateName, Param1Type, Param2Type, Param3Type) \
	DURIN_DECLARE_DELEGATE(Durin::EDelegateThreadSafety::ThreadSafe, DelegateName, void, Param1Type, Param2Type, Param3Type)

#define DECLARE_TS_DELEGATE_RetVal(ReturnType, DelegateName) \
	DURIN_DECLARE_DELEGATE(Durin::EDelegateThreadSafety::ThreadSafe, DelegateName, ReturnType)
#define DECLARE_TS_DELEGATE_RetVal_OneParam(ReturnType, DelegateName, Param1Type) \
	DURIN_DECLARE_DELEGATE(Durin::EDelegateThreadSafety::ThreadSafe, DelegateName, ReturnType, Param1Type)
#define DECLARE_TS_DELEGATE_RetVal_TwoParams(ReturnType, DelegateName, Param1Type, Param2Type) \
	DURIN_DECLARE_DELEGATE(Durin::EDelegateThreadSafety::ThreadSafe, DelegateName, ReturnType, Param1Type, Param2Type)
#define DECLARE_TS_DELEGATE_RetVal_ThreeParams(ReturnType, DelegateName, Param1Type, Param2Type, Param3Type) \
	DURIN_DECLARE_DELEGATE(Durin::EDelegateThreadSafety::ThreadSafe, DelegateName, ReturnType, Param1Type, Param2Type, Param3Type)

#define DECLARE_TS_MULTICAST_DELEGATE(DelegateName) \
	DURIN_DECLARE_MULTICAST_DELEGATE(Durin::EDelegateThreadSafety::ThreadSafe, DelegateName)
#define DECLARE_TS_MULTICAST_DELEGATE_OneParam(DelegateName, Param1Type) \
	DURIN_DECLARE_MULTICAST_DELEGATE(Durin::EDelegateThreadSafety::ThreadSafe, DelegateName, Param1Type)
#define DECLARE_TS_MULTICAST_DELEGATE_TwoParams(DelegateName, Param1Type, Param2Type) \
	DURIN_DECLARE_MULTICAST_DELEGATE(Durin::EDelegateThreadSafety::ThreadSafe, DelegateName, Param1Type, Param2Type)
#define DECLARE_TS_MULTICAST_DELEGATE_ThreeParams(DelegateName, Param1Type, Param2Type, Param3Type) \
	DURIN_DECLARE_MULTICAST_DELEGATE(Durin::EDelegateThreadSafety::ThreadSafe, DelegateName, Param1Type, Param2Type, Param3Type)
