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

	auto OpenDockPanel(const Dock::FLayout& Layout, FVector2f Extent, std::string_view Panel) -> Dock::FEdit
	{
		using namespace Dock;
		FEdit Edit{EAction::Open, {LevelRootKey, std::string(Panel)}};
		if (Panel != DiagnosticsPanel) return Edit;
		for (const auto& Area : Layout.Areas)
			if (Contains(Area.Root, Edit.Key)) return Edit;

		// A compact presentation may have folded separate persisted stacks into one.
		// Do not cover the scene which must render the requested frame.
		auto FindSide = [&](auto&& Self, const FNode& Node) -> FKey {
			if (Node.Kind == EKind::Stack)
				return Contains(Node, {LevelRootKey, "Viewport"}) ? FKey{} : Node.Selected;
			for (const auto& Child : Node.Children | std::views::reverse)
				if (auto Key = Self(Self, Child); !Key.Panel.empty()) return Key;
			return {};
		};
		for (const auto& Area : Layout.Areas)
		{
			Edit.Target = &Area == &Layout.Areas.front()
				? FindSide(FindSide, ArrangeDockRoot(Area.Root, Extent, {})) : FindSide(FindSide, Area.Root);
			if (!Edit.Target.Panel.empty()) return Edit;
		}
		Edit.Action = EAction::Float;
		return Edit;
	}

	auto MakeDockProfile() -> Dock::FProfile
	{
		using namespace Dock;
		const std::string Scope = Workspace::RootKey;
		return {Scope, 1, {{"Viewport", true}, {"Outliner"}, {"Details"}, {DiagnosticsPanel}},
			Split(EKind::Horizontal, 1 - RightColumnShare, Stack({Scope, "Viewport"}),
				Split(EKind::Vertical, OutlinerShare, Stack({Scope, "Outliner"}), Stack({Scope, "Details"})))};
	}
}
