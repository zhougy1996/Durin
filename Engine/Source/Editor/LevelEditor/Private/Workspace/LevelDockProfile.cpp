#include "Workspace/LevelDockProfile.h"

#include "Workspace/LevelEditorWorkspace.h"

namespace Durin::LevelEditor
{
	auto ArrangeDockRoot(const Dock::FNode& Root, FVector2f Extent, const Dock::FKey& Preferred) -> Dock::FNode
	{
		// Allow for tab headers, the tree controls and at least one row. These are
		// presentation constraints, independent of the persisted profile's validity.
		static const auto Presentation = [] {
			auto Profile = MakeDockProfile();
			for (auto& Panel : Profile.Panels)
			{
				Panel.MinWidth = 320;
				Panel.MinHeight = Panel.Id == "Outliner" ? 260 : 160;
			}
			return Profile;
		}();
		return Dock::FitRoot(Presentation, Root, Extent.x, Extent.y, Preferred);
	}

	auto MakeDockProfile() -> Dock::FProfile
	{
		using namespace Dock;
		const std::string Scope = Workspace::RootKey;
		return {Scope, 1, {{"Viewport", true}, {"Outliner"}, {"Details"}},
			Split(EKind::Horizontal, 1 - RightColumnShare, Stack({Scope, "Viewport"}),
				Split(EKind::Vertical, OutlinerShare, Stack({Scope, "Outliner"}), Stack({Scope, "Details"})))};
	}
}
