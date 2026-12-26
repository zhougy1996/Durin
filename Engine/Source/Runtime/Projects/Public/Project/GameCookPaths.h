#pragma once

#include "CoreMinimal.h"
#include "Misc/FilePath.h"
#include "Misc/Paths.h"

namespace Durin
{
	struct FGameCookPaths
	{
		std::filesystem::path Cache;
		std::filesystem::path Logs;
	};

	inline auto GameCookTargetDirectory(std::string_view Platform, std::string_view Configuration) -> std::filesystem::path
	{
		return std::filesystem::path(Platform == "MacOS" ? "MacOS-arm64" : "Win64-x64") / Configuration;
	}

	inline auto CookPathsOverlap(const std::filesystem::path& A, const std::filesystem::path& B) -> bool
	{
		std::filesystem::path Relative;
		return FPaths::TryMakeLexicalRelativePath(A, B, Relative) || FPaths::TryMakeLexicalRelativePath(B, A, Relative);
	}

	// Resolve the same environment the child will see, including backend overrides.
	inline auto ResolveGameCookPaths(const std::filesystem::path& Project, const std::filesystem::path& Cook,
		std::string_view Platform, std::string_view Configuration,
		const std::map<std::string, std::optional<std::string>>& Environment = {})
		-> std::expected<FGameCookPaths, std::string>
	{
		const auto Parent = [&](const char* Name, const std::filesystem::path& Default) {
			const auto It = Environment.find(Name);
			if (It != Environment.end()) return It->second ? FilePathFromUtf8(*It->second) : Default;
			if (const auto* Value = std::getenv(Name)) return FilePathFromUtf8(Value);
			return Default;
		};
		const auto Cache = Parent("DURIN_COOK_DDC_ROOT", Project / "DerivedDataCache/Cook");
		const auto Logs = Parent("DURIN_COOK_LOG_ROOT", Project / "Saved/Logs/Cook");
		if (!Cache.is_absolute() || !Logs.is_absolute())
			return std::unexpected("Cook cache and log overrides must be absolute paths.");
		std::error_code Error;
		const auto Output = std::filesystem::weakly_canonical(Cook, Error);
		if (Error) return std::unexpected(Error.message());
		FGameCookPaths Paths;
		Paths.Cache = std::filesystem::weakly_canonical(Cache / GameCookTargetDirectory(Platform, Configuration), Error);
		if (Error) return std::unexpected(Error.message());
		Paths.Logs = std::filesystem::weakly_canonical(Logs, Error);
		if (Error) return std::unexpected(Error.message());
		if (CookPathsOverlap(Output, Paths.Cache) || CookPathsOverlap(Output, Paths.Logs)
			|| CookPathsOverlap(Paths.Cache, Paths.Logs))
			return std::unexpected("Cook output, target cache and logs must be disjoint.");
		return Paths;
	}
}
