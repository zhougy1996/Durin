#include "Workspace/LevelDockProfile.h"

#include "Docking/TabManager.h"
#include "Workspace/LevelEditorWorkspace.h"

namespace Durin::LevelEditor
{
	auto FindDockTarget(const Dock::FTabManager& Tabs, const Dock::FKey& Key) -> std::optional<Dock::FKey>
	{
		if (Key.Panel != DiagnosticsPanel || Tabs.FindArea(Key)) return Dock::FKey{};
		// Keep the viewport visible while capturing diagnostics.
		auto Target = Tabs.FindStackOutside({LevelRootKey, "Viewport"});
		if (Target == Dock::FKey{}) return std::nullopt;
		return Target;
	}

	auto MakeDockProfile() -> Dock::FProfile
	{
		using namespace Dock;
		const std::string Scope = Workspace::RootKey;
		return {Scope, 1, {{.Id = "Viewport", .bRequired = true, .FloatingSize = {960, 640}}, {"Outliner"}, {"Details"}, {DiagnosticsPanel}},
			Split(EKind::Horizontal, 1 - RightColumnShare, Stack({Scope, "Viewport"}),
				Split(EKind::Vertical, OutlinerShare, Stack({Scope, "Outliner"}), Stack({Scope, "Details"})))};
	}
}
