#include "Workspace/WorkspaceMenus.h"

#include "AssetDefinition/AssetDefinition.h"
#include "AssetDefinition/AssetDefinitionRegistry.h"
#include "Editor/EditorEngine.h"
#include "Notifications/Notification.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/ToolkitManager.h"
#include "Toolkits/AssetEditorToolkit.h"
#include "Widgets/SMenuAnchor.h"

namespace Durin::MainFrame
{
	namespace
	{
		auto OpenRecent(DAssetEditorSubsystem& Editors, const FAssetOpenTarget& Target) -> void
		{
			const auto* Definition = FAssetDefinitionRegistry::Get().GetAssetDefinitionForClass(Target.AssetClassName);
			if (!Definition) return;
			TStrongObjectPtr<const DAssetDefinition> Lifetime(Definition);
			FAssetActivateArgs Args{.AssetEditors = &Editors, .Assets = {Target}};
			Args.Assets = Definition->PrepareToActivateAssets(Args);
			if (Args.Assets.empty()) return;
			if (!Editors.OpenAssets({.AssetEditors = &Editors, .Assets = std::move(Args.Assets)}))
				if (auto* Editor = Editors.GetEditor()) Editor->GetNotificationManager().Post({.Type = ENotificationType::Warning,
					.Message = "The recent asset could not be opened.", .Details = Target.AssetPath.ToString()});
		}
	}

	auto FWorkspaceAssetMenus::Capture(DAssetEditorSubsystem& Subsystem) -> void
	{
		FMenuEntries Assets, Open, Layouts;
		for (const auto& Target : Subsystem.GetRecentAssets())
			Assets.push_back({Target.AssetPath.ToString(), {
				[Weak = TWeakObjectPtr<DAssetEditorSubsystem>(&Subsystem), Target] {
					if (auto* Host = Weak.Get()) OpenRecent(*Host, Target);
				}}});
		for (const auto& Owner : FToolkitManager::Get().GetToolkits(&Subsystem))
		{
			const auto Label = Owner->GetEditorName().ToString() + " - " + Owner->GetEditorDisplayName()
				+ (Owner->GetOpenMethod() == EAssetOpenMethod::View ? " (View)" : "")
				+ (Owner->GetInstanceKey().empty() ? "" : " [" + std::string(Owner->GetInstanceKey()) + "]");
			const auto Weak = std::weak_ptr(Owner);
			FMenuEntryBlock Entry{Label, {
				.CanExecute = [Weak] {
					auto Current = Weak.lock();
					return Current && Current->IsEditorOpen() && Current->GetAssetEditorSubsystem();
				},
				.IsChecked = [Weak] {
					auto Current = Weak.lock();
					auto* Host = Current && Current->IsEditorOpen() ? Current->GetAssetEditorSubsystem() : nullptr;
					return Host && Host->GetActiveAssetToolkit() == Current;
				}}};
			Entry.Action.Execute = [Weak] {
				if (auto Current = Weak.lock(); Current && Current->IsEditorOpen()) Current->FocusWindow();
			};
			Open.push_back(Entry);
			if (Owner->GetToolkitMode() != EToolkitMode::WorldCentric)
			{
				Entry.Action.Execute = [Weak] {
					if (auto Current = Weak.lock(); Current && Current->IsEditorOpen()) Current->ResetLayout();
				};
				Layouts.push_back(std::move(Entry));
			}
		}
		Recent = std::make_shared<const FMenuEntries>(std::move(Assets));
		Editors = std::make_shared<const FMenuEntries>(std::move(Open));
		Reset = std::make_shared<const FMenuEntries>(std::move(Layouts));
	}
}
