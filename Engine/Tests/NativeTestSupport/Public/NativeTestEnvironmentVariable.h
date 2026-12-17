#pragma once

#include "CoreMinimal.h"

namespace Durin::Testing
{
	class FScopedEnvironmentVariable final
	{
	public:
		FScopedEnvironmentVariable(const char* InName, const char* Value) : Name(InName)
		{
			if (const char* Old = std::getenv(Name.c_str())) Previous = Old;
			if (Set(Value) != 0) throw std::runtime_error("Cannot configure test variable " + Name);
		}

		~FScopedEnvironmentVariable()
		{
			const int Result = Set(Previous ? Previous->c_str() : nullptr);
			requiref(Result == 0, "Failed to restore {}", Name);
		}

		FScopedEnvironmentVariable(const FScopedEnvironmentVariable&) = delete;
		auto operator=(const FScopedEnvironmentVariable&) -> FScopedEnvironmentVariable& = delete;

	private:
		auto Set(const char* Value) const -> int
		{
#if defined(_WIN32)
			return _putenv_s(Name.c_str(), Value ? Value : "");
#else
			return Value ? setenv(Name.c_str(), Value, 1) : unsetenv(Name.c_str());
#endif
		}

		std::string Name;
		std::optional<std::string> Previous;
	};
}
