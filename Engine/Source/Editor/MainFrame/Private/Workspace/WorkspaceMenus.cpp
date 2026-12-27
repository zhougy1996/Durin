#include "Workspace/WorkspaceMenus.h"

#include "AssetDefinition/AssetDefinition.h"
#include "AssetDefinition/AssetDefinitionRegistry.h"
#include "Editor/EditorEngine.h"
#include "Notifications/Notification.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Toolkits/ToolkitManager.h"
#include "Toolkits/AssetEditorToolkit.h"

namespace Durin::MainFrame
{
	auto MakeWorkspaceMenu(std::vector<FEditorToolAction> Entries) -> std::shared_ptr<const FMonaMenu>
	{
		auto Items = std::make_shared<const std::vector<FEditorToolAction>>(std::move(Entries));
		return std::make_shared<const FMonaMenu>(FMonaMenu{Items->size(),
			[Items](size_t Index) { return Items->at(Index).Query(); },
			[Items](size_t Index) { if (auto& Execute = Items->at(Index).Execute) Execute(); }});
	}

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
		std::vector<FEditorToolAction> Assets, Open, Layouts;
		for (const auto& Target : Subsystem.GetRecentAssets())
			Assets.push_back({[Label = Target.AssetPath.ToString()] { return FMonaMenuEntry{Label}; },
				[Weak = TWeakObjectPtr<DAssetEditorSubsystem>(&Subsystem), Target] {
					if (auto* Host = Weak.Get()) OpenRecent(*Host, Target);
				}});
		for (const auto& Owner : FToolkitManager::Get().GetToolkits(&Subsystem))
		{
			const auto Label = Owner->GetEditorName().ToString() + " - " + Owner->GetEditorDisplayName()
				+ (Owner->GetOpenMethod() == EAssetOpenMethod::View ? " (View)" : "")
				+ (Owner->GetInstanceKey().empty() ? "" : " [" + std::string(Owner->GetInstanceKey()) + "]");
			const auto Weak = std::weak_ptr(Owner);
			auto Entry = [Weak, Label] {
				auto Current = Weak.lock();
				auto* Host = Current && Current->IsEditorOpen() ? Current->GetAssetEditorSubsystem() : nullptr;
				return FMonaMenuEntry{Label, {}, Host != nullptr, Host && Host->GetActiveAssetToolkit() == Current};
			};
			Open.push_back({Entry, [Weak] {
				if (auto Current = Weak.lock(); Current && Current->IsEditorOpen()) Current->FocusWindow();
			}});
			if (Owner->GetToolkitMode() != EToolkitMode::WorldCentric)
				Layouts.push_back({Entry, [Weak] {
					if (auto Current = Weak.lock(); Current && Current->IsEditorOpen()) Current->ResetLayout();
				}});
		}
		Recent = MakeWorkspaceMenu(std::move(Assets));
		Editors = MakeWorkspaceMenu(std::move(Open));
		Reset = MakeWorkspaceMenu(std::move(Layouts));
	}
}
