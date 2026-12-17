#pragma once

#include "CoreMinimal.h"
#include "DObject/AssetPath.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/WeakObjectPtr.h"
#include "Settings/EditorSettings.h"

namespace Durin
{
	class DEditorEngine;
	class DGameMapsSettings;
}

namespace Durin::MainFrame
{
	class FGameMapsSettingsPage
	{
	public:
		static constexpr const char* PageId = "project.maps";
		explicit FGameMapsSettingsPage(DEditorEngine& Editor);

	private:
		auto Reload(bool bReadDisk = true) -> void;
		auto Draw(std::string& OutError) -> void;

		TWeakObjectPtr<DEditorEngine> Editor;
		TStrongObjectPtr<DGameMapsSettings> Draft;
		FSoftObjectPath SavedStartupMap;
		FSoftObjectPath SavedDefaultMap;
		std::string ProjectFile;
		std::string LoadError;
		std::array<char, 128> StartupSearch{};
		std::array<char, 128> DefaultSearch{};
		FEditorSettingsPageRegistration Registration;
	};
}
