#include "Panels/AssetCreationDialog.h"
#include "Panels/BrowserName.h"
#include "Framework/Application/SlateApplication.h"
#include "CoreGlobals.h"
#include "Editor/EditorWindowPresentation.h"
#include "Framework/WorkspaceDialogForm.h"
#include "Import/AssetDestinationValidation.h"
#include "Widgets/MWindow.h"
#include "Widgets/MButton.h"
#include "Widgets/MLabel.h"
#include "Widgets/MScrollBox.h"

namespace Durin::ContentBrowser::Private
{
	namespace
	{
		auto Validate(std::string_view Directory, std::string_view Name, FTopLevelAssetPath& Path) -> std::string
		{
			if (Name.size() >= 256) return "Name is too long.";
			const auto Destination = InspectAssetDestination(std::format("{}{}", Directory, Name));
			if (!Destination) return FormatAssetDestinationValidation(Destination);
			const auto Result = FTopLevelAssetPath::TryCreateWithDiagnostic(Destination.AssetPath, Name, Path);
			return Result ? std::string{} : ToString(Result.error());
		}

		struct FCreationPrompt : FWorkspaceDialog
		{
			bool bSubmit = false;
			bool bNameChanged = true;
		};

		auto ShowCreationDialog(const FExtensionInvocation& Invocation, const std::weak_ptr<FAssetCreationDescriptor>& Provider,
			const FMountCreationWindow& Mount) -> void
		{
			auto Descriptor = Provider.lock();
			if (!Descriptor || !Mona::FSlateApplication::IsInitialized()) return;
			auto& App = Mona::FSlateApplication::Get();
			if (!App.CanAddModalWindow()) return;
			auto Parent = App.GetActiveModalWindow();
			if (!Parent) Parent = App.GetActiveTopLevelWindow();
			auto Prompt = std::make_shared<FCreationPrompt>();
			Prompt->Title = "Create " + Descriptor->Label;
			auto Name = MNew<MBrowserName>({Descriptor->DefaultName});
			Descriptor.reset();
			Name->SetOnTextChanged([Weak = std::weak_ptr(Prompt)](std::string_view) {
				if (auto P = Weak.lock()) P->bNameChanged = true;
			});
			Name->Submit = [Weak = std::weak_ptr(Prompt)] { if (auto P = Weak.lock()) P->bSubmit = true; };
			std::string Directory = Invocation.Context.VirtualDirectory;
			if (!Directory.ends_with('/')) Directory += '/';
			auto Form = MNew<MWorkspaceDialogForm>({Prompt, 460, 240, MWorkspaceDialogForm::EKind::Edit});
			const auto Folder = Directory == "/" ? Directory : Directory.substr(0, Directory.size() - 1);
			auto Location = MNew<MEllipsisLabel>({.Text = "Folder: " + Folder, .Role = "Caption"});
			Location->SetMiddleEllipsis(true, '/');
			Form->AddSlot({.Content = Location, .Layout = {.Padding = {16, 0, 16, 4}}});
			Name->SetName("Asset name");
			auto Field = MNew<MHorizontalBox>({});
			Field->AddSlot({.Content = MNew<MLabel>({.Text = "Name"}), .Layout = {.Padding = {0, 0, 8, 0}, .Vertical = EMonaAlign::Center}});
			Field->AddSlot({.Content = Name, .Placement = FMonaBoxSize::Fill()});
			Form->AddSlot({.Content = Field, .Layout = {.Padding = {16, 0, 16, 6}}});
			auto Issue = MNew<MWrappedLabel>({.Text = "", .Role = "ErrorText"});
			auto Scroll = MNew<MScrollBox>({});
			Scroll->AddSlot({.Content = Issue});
			Form->AddSlot({.Content = Scroll, .Placement = FMonaBoxSize::Fill(), .Layout = {.Padding = {16, 0, 16, 8}}});
			auto Create = MNew<MButton>({.Caption = "Create", .OnClick = Name->Submit});
			Prompt->InitialFocus = Name;
			Form->AddActions(Create);

			auto Window = MNew<MWindow>({});
			Window->SetTitle(Prompt->Title);
			const bool Mounted = Mount(Window, Prompt->Content);
			std::string CreatedPath, ClassName;
			bool WasAllowed = false;
			const auto& Host = Invocation.Host;
			const bool Opened = Mounted && App.AddModalWindow(Window, {.Parent = Parent, .InitialFocus = Prompt->InitialFocus, .OnTick = [&] {
				if (Prompt->bCancelled || Host.IsExpired() || Provider.expired()) return Window->RequestDestroyWindow();
				const bool Changed = std::exchange(Prompt->bNameChanged, false);
				const bool Submit = std::exchange(Prompt->bSubmit, false);
				const bool Allowed = Invocation.bAllowAssetMutation && (!Host.CanMutateContent || Host.CanMutateContent());
				if (!Submit && !Changed && Allowed == WasAllowed) return;
				const auto Draft = Name->GetCurrentText();
				WasAllowed = Allowed;
				FTopLevelAssetPath Path;
				auto Error = Allowed ? Validate(Directory, Draft, Path) : "Asset creation is currently disabled.";
				Create->SetEnabled(Error.empty());
				if (Submit && Error.empty())
				{
					auto Current = Provider.lock();
					if (!Current || Host.IsExpired()) return Window->RequestDestroyWindow();
					if (Current->Create(Path, Error))
					{
						CreatedPath = Path.ToString();
						ClassName = Current->AssetClassNameToOpen;
						return Window->RequestDestroyWindow();
					}
					if (Error.empty()) Error = "Could not create the asset.";
				}
				Scroll->ScrollBy(-Scroll->GetOffset());
				Issue->SetText(std::move(Error));
			}});
			if (!Opened)
			{
				if (Window->IsMounted()) Window->RequestDestroyWindow();
				App.FlushPendingWindowDestroys();
				if (Invocation.ReportError) Invocation.ReportError("Could not open the asset creation window.");
				return;
			}
			// Restore focus before a newly opened asset editor takes ownership.
			if (CreatedPath.empty() || Host.IsExpired() || IsEngineExitRequested()) return;
			if (Invocation.RevealAsset) Invocation.RevealAsset(CreatedPath);
			if (!Host.IsExpired() && !ClassName.empty() && Invocation.OpenAsset
				&& !Invocation.OpenAsset(CreatedPath, ClassName) && Invocation.ReportError)
				Invocation.ReportError("The asset was created, but its editor could not be opened.");
		}
	}

	auto RegisterAssetCreationWithMount(FAssetCreationDescriptor Descriptor, std::string& OutError,
		FMountCreationWindow Mount) -> FScopedExtensionRegistration
	{
		if (!Descriptor.Create || Descriptor.DefaultName.empty() || Descriptor.DefaultName.size() >= 256)
		{
			OutError = "Asset creation requires a default name and a creation callback.";
			return {};
		}
		// Only the registration owns the provider. A menu snapshot or open dialog cannot keep it alive.
		auto Provider = std::make_shared<FAssetCreationDescriptor>(std::move(Descriptor));
		auto Registration = RegisterExtension({
			.Id = Provider->Id,
			.Label = Provider->Label,
			.Category = EExtensionCategory::Create,
			.Order = Provider->Order,
			.Mutation = EContentMutation::MutatesContent,
			.IsApplicable = [](const auto& Context) { return !Context.VirtualDirectory.empty(); },
			.Invoke = [Weak = std::weak_ptr(Provider), Mount = std::move(Mount)](const auto& Invocation) {
				ShowCreationDialog(Invocation, Weak, Mount);
			},
		}, OutError);
		if (!Registration.IsValid()) return {};
		return FScopedExtensionRegistration([Provider, Handle = std::make_shared<FScopedExtensionRegistration>(std::move(Registration))] {
			Handle->Reset();
		});
	}
}

namespace Durin::ContentBrowser
{
	auto RegisterAssetCreation(FAssetCreationDescriptor Descriptor, std::string& OutError) -> FScopedExtensionRegistration
	{
		return Private::RegisterAssetCreationWithMount(std::move(Descriptor), OutError, [](const auto& Window, const auto& Content) {
			return MountEditorWindow(Window, Content, {460, 240}, {320, 220});
		});
	}
}
