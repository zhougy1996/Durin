#include "Import/MeshCoordinateImportModel.h"
#include "StaticMesh/StaticMeshImportSettings.h"

namespace Durin
{
	auto FMeshCoordinateImportModel::Reset() -> void
	{
		SetPreset(EPreset::Durin);
	}

	auto FMeshCoordinateImportModel::SetPreset(EPreset InPreset) -> void
	{
		Preset = InPreset;
		if (Preset == EPreset::Durin)
			Settings = FStaticMeshImportSettings::MakeDurin();
		else if (Preset == EPreset::YUpNegativeZForward)
			Settings = FStaticMeshImportSettings::MakeYUpNegativeZForward();
	}

	auto FMeshCoordinateImportModel::IsSettingsAreValid(std::optional<std::string>& OutInvalidReason) const -> bool
	{
		const auto Validation = Settings.Validate();
		if (!Validation)
		{
			OutInvalidReason = FormatStaticMeshImportSettingsError(Validation.error());
			return false;
		}
		OutInvalidReason.reset();
		return true;
	}
}
