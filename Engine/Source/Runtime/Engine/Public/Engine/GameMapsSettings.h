#pragma once

#include "CoreMinimal.h"
#include "EngineAPI.h"
#include "DObject/Object.h"
#include "DObject/SoftObjectPtr.h"
#include "GameMapsSettings.gen.h"

namespace Durin
{
	class DWorld;
	struct FProjectInfo;
	struct FProjectGameSettings;

	// Project map selections. The project YAML remains the persistence authority.
	DCLASS()
	class DGameMapsSettings final : public DObject
	{
		GENERATED_BODY()
	public:
		explicit DGameMapsSettings(const FObjectInitializer& Initializer) : Super(Initializer) {}

		DPROPERTY(Edit, Category = "Default Maps")
		TSoftObjectPtr<DWorld> EditorStartupMap;

		DPROPERTY(Edit, Category = "Default Maps")
		TSoftObjectPtr<DWorld> GameDefaultMap;

		ENGINE_API static auto IsInProjectMount(std::string_view MountRoot, const FPackagePath& Path) -> bool;
		ENGINE_API static auto LoadEditorStartupMap(const FProjectInfo& Project, FSoftObjectPath& OutPath, std::string& OutError) -> bool;
		ENGINE_API static auto LoadGameDefaultMap(const FProjectInfo& Project, FSoftObjectPath& OutPath, std::string& OutError) -> bool;
		ENGINE_API static auto ParseGameDefaultMap(const FProjectGameSettings& Game, FPackagePath& OutPath)
			-> std::expected<void, FObjectPathError>;
		// Absent values leave their authored keys untouched. Empty paths explicitly clear a setting.
		ENGINE_API static auto SaveMaps(const FProjectInfo& Project,
			const std::optional<FSoftObjectPath>& StartupMap, const std::optional<FSoftObjectPath>& DefaultMap,
			std::string& OutError) -> bool;
	};
}
