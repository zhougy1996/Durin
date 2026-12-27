#pragma once

#include "CoreMinimal.h"

#include "DObject/Class.h"

namespace Durin
{
	// Property resolvers can construct other types before their registrants run.
	// Keep those types in the same batch until all outer registrations have returned.
	struct FTypeRegistrationBatch
	{
		inline static FTypeRegistrationBatch* Current = nullptr;
		std::vector<DClass*> Classes;
		std::vector<DStruct*> Structs;

		FTypeRegistrationBatch() { require(!Current); Current = this; }
		~FTypeRegistrationBatch() { Current = nullptr; }
		FTypeRegistrationBatch(const FTypeRegistrationBatch&) = delete;
		auto operator=(const FTypeRegistrationBatch&) -> FTypeRegistrationBatch& = delete;
	};

	template<typename T>
	class TDeferredRegistry
	{
	public:
		using TInfo = T;
		using TType = T::TType;
		using TRegisterFunc = TType* (*)();

		struct FRegistrant
		{
			const char* Name;
			TRegisterFunc OuterRegister;
			TRegisterFunc InnerRegister;
			TInfo* Info = nullptr;
		};

		static auto Get() -> TDeferredRegistry&
		{
			static TDeferredRegistry Registry;
			return Registry;
		}

		auto AddRegistration(TRegisterFunc InOuterRegister, TRegisterFunc InInnerRegister, const char* InName, TInfo& InInfo) -> void
		{
			FRegistrant NewRegistrant;

			NewRegistrant.Name = InName;
			NewRegistrant.OuterRegister = InOuterRegister;
			NewRegistrant.InnerRegister = InInnerRegister;
			NewRegistrant.Info = &InInfo;

			Registrations.push_back(NewRegistrant);
		}

		auto GetRegistrations() -> std::vector<FRegistrant>& { return Registrations; }

		auto ClearRegistrations() -> void { std::vector<FRegistrant>().swap(Registrations); }

	private:
		std::vector<FRegistrant> Registrations;
	};


	using FClassDeferredRegistry = TDeferredRegistry<FClassRegistrationInfo>;
	using FEnumDeferredRegistry = TDeferredRegistry<FEnumRegistrationInfo>;
}

