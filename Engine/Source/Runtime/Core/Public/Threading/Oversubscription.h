#pragma once

#include "CoreAPI.h"

namespace Durin::LowLevelTasks::Private
{
	class CORE_API FOversubscriptionAllowedScope
	{
	public:
		explicit FOversubscriptionAllowedScope(bool bAllowed);
		~FOversubscriptionAllowedScope();
		FOversubscriptionAllowedScope(const FOversubscriptionAllowedScope&) = delete;
		auto operator=(const FOversubscriptionAllowedScope&) -> FOversubscriptionAllowedScope& = delete;
	private:
		bool Previous;
	};

}

namespace Durin::LowLevelTasks
{
	class CORE_API FOversubscriptionScope
	{
	public:
		explicit FOversubscriptionScope(bool bCondition = true);
		~FOversubscriptionScope();
		FOversubscriptionScope(const FOversubscriptionScope&) = delete;
		auto operator=(const FOversubscriptionScope&) -> FOversubscriptionScope& = delete;
	private:
		bool Active;
	};
}
