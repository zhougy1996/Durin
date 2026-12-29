#include "Workspace/LevelDockProfile.h"

#include "Workspace/LevelEditorWorkspace.h"

namespace Durin::LevelEditor
{
	auto MakeDockProfile() -> Dock::FProfile
	{
		using namespace Dock;
		const std::string Scope = Workspace::RootKey;
		return {Scope, 1, {{.Id = "Viewport", .bRequired = true, .FloatingSize = {960, 640}}, {"Outliner"}, {"Details"},
			{.Id = DiagnosticsPanel, .bStandalone = true, .FloatingSize = {1280, 800}}},
			Split(EKind::Horizontal, 1 - RightColumnShare, Stack({Scope, "Viewport"}),
				Split(EKind::Vertical, OutlinerShare, Stack({Scope, "Outliner"}), Stack({Scope, "Details"})))};
	}
}
