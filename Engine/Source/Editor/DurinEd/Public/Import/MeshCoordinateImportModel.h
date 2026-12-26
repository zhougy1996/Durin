#pragma once

#include "CoreMinimal.h"

#include "DurinEdAPI.h"
#include "StaticMesh/StaticMeshImportSettings.h"

namespace Durin
{
	class FMeshCoordinateImportModel
	{
	public:
		enum class EPreset : uint8
		{
			Durin,
			YUpNegativeZForward,
			Custom
		};

		static constexpr const char* PresetNames[] = {
			"Durin (+X Forward, +Y Right, +Z Up)",
			"Y-Up / -Z Forward (+X Right)",
			"Custom"};
		static constexpr const char* AxisNames[] = {
			"+X", "-X", "+Y", "-Y", "+Z", "-Z"};
		auto GetPreset() const -> EPreset { return Preset; }
		DURINED_API auto Reset() -> void;
		DURINED_API auto SetPreset(EPreset InPreset) -> void;
		DURINED_API auto Draw() -> void;
		DURINED_API auto IsSettingsAreValid(std::optional<std::string>& OutInvalidReason) const -> bool;
		auto GetSettings() -> FStaticMeshImportSettings& { return Settings; }
		auto GetSettings() const -> const FStaticMeshImportSettings& { return Settings; }

	private:
		FStaticMeshImportSettings Settings = FStaticMeshImportSettings::MakeDurin();
		EPreset Preset = EPreset::Durin;
	};
}
