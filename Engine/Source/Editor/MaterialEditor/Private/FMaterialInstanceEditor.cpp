#include "PropertyEditor/PropertyHandle.h"
#include "FMaterialInstanceEditor.h"
#include "Widgets/MaterialControls.h"

#include "Asset/Asset.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/ObjectGraphReplacement.h"
#include "DObject/Package.h"
#include "DObject/ObjectLifecycle.h"
#include "Delegates/Delegate.h"
#include "MaterialEditorUI.h"
#include "Materials/MaterialFwd.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Settings/MaterialEditorProfileSettings.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Widgets/MaterialParameterPanelModel.h"
#include "Widgets/MaterialPreview.h"
#include "Widgets/MonaAttribute.h"
#include "Workspace/MaterialEditorWorkspace.h"

namespace Durin::MaterialEditor
{
	FMaterialInstanceEditor::FMaterialInstanceEditor()
		: ProfileSettings(std::make_unique<FMaterialEditorProfileSettings>())
	{
	}

	FMaterialInstanceEditor::~FMaterialInstanceEditor()
	{
		ReleasePreview();
	}

	auto FMaterialInstanceEditor::GetToolkitId() const -> const FAssetEditorToolkitId&
	{
		return Workspace::Type;
	}

	auto FMaterialInstanceEditor::GetLayoutVersion() const -> uint32
	{
		return Workspace::LayoutVersion;
	}

	auto FMaterialInstanceEditor::OnOpenAsset(DObject& Object) -> bool
	{
		if (Source) return false;
		Source.Reset(Cast<DMaterialInstance>(&Object));
		return IsValid(Source.Get());
	}

	auto FMaterialInstanceEditor::OnActivateAsset(DObject& Object) -> void
	{
		EditorSession.Activate(&Object);
	}

	auto FMaterialInstanceEditor::OnCloseAsset(DObject&) -> void
	{
		Parameters.reset();
		Source.Reset();
		ReleasePreview();
	}

	auto FMaterialInstanceEditor::OnIsAssetDirty(const DObject& Object) const -> bool
	{
		return EditorSession.IsDirty(&Object);
	}

	auto FMaterialInstanceEditor::OnCanSaveAsset(const DObject& Object) const -> bool
	{
		return EditorSession.CanSave(&Object);
	}

	auto FMaterialInstanceEditor::OnSaveAsset(DObject& Object) -> bool
	{
		const TStrongObjectPtr<DObject> Target(&Object);
		return IsEditorOpen() && Source.Get() == Target.Get()
			&& EditorSession.Save(Target.Get(), {}, [this](std::string Message) { SetError(std::move(Message)); });
	}

	auto FMaterialInstanceEditor::OnDiscardAsset(DObject& Object) -> bool
	{
		return RequestDeactivate() && EditorSession.Discard(&Object, {},
			[this](std::string Message) { SetError(std::move(Message)); });
	}

	auto FMaterialInstanceEditor::GetSessionAsset() const -> std::optional<DObject*>
	{
		auto* Instance = Source.Get();
		return IsValid(Instance) ? Instance : nullptr;
	}

	class FMaterialInstanceEditor::FReloadParticipant final : public IObjectReplacementParticipant
	{
	public:
		explicit FReloadParticipant(std::shared_ptr<FMaterialInstanceEditor> InOwner) : Owner(std::move(InOwner)) {}

		auto Prepare(const FObjectReplacementMap& Map) -> std::expected<void, FObjectReplacementError> override
		{
			Abort();
			const auto* Entry = Map.Find(Owner->Source.Get());
			if (!Entry) return {};
			if (!Owner->RequestDeactivate() || !Owner->IsEditorOpen()
				|| Owner->Source.Get() != Entry->Previous)
				return std::unexpected(FObjectReplacementError{.Code = EObjectReplacementError::Busy});
			Replacement.Reset(Cast<DMaterialInstance>(Entry->Replacement));
			if (!Replacement)
				return std::unexpected(FObjectReplacementError{.Code = EObjectReplacementError::UnmappedReference});
			Previous = FObjectKey(Entry->Previous);
			return {};
		}
		auto Validate() const -> bool override
		{
			return Owner->IsEditorOpen() && (!Replacement || FObjectKey(Owner->Source.Get()) == Previous);
		}
		auto CoversNativeReferences(const DObject&) const -> bool override { return false; }
		auto GetStrongReferenceCount(const DObject& Object) const -> uint32 override
		{
			return Previous == FObjectKey(&Object) ? 1 : 0;
		}
		auto Commit() noexcept -> void override
		{
			if (Replacement) Owner->Source = std::move(Replacement);
		}
		auto Abort() noexcept -> void override
		{
			Replacement.Reset();
			Previous = {};
		}
		auto CanRetire() const -> bool override { return true; }
	private:
		std::shared_ptr<FMaterialInstanceEditor> Owner;
		FObjectKey Previous;
		TStrongObjectPtr<DMaterialInstance> Replacement;
	};

	auto FMaterialInstanceEditor::CreateReloadParticipant() -> std::shared_ptr<IObjectReplacementParticipant>
	{
		auto Owner = std::dynamic_pointer_cast<FMaterialInstanceEditor>(weak_from_this().lock());
		return Owner ? std::make_shared<FReloadParticipant>(std::move(Owner)) : nullptr;
	}

	auto FMaterialInstanceEditor::OnAssetReloaded(DObject&) -> void
	{
		Parameters.reset();
		ReleasePreview();
	}

	auto FMaterialInstanceEditor::PostInitAssetEditor() -> void
	{
		if (auto* Editors = GetAssetEditorSubsystem()) EditorSession.BindEditor(Editors->GetEditor());
		ProfileSettings->SelectStorage("MaterialEditor/Profiles/" + FXxHash128::HashBuffer(GetLayoutProfileKey()).ToString() + ".yaml");
		SettingsPage = FEditorSettingsPageRegistration({
			.Id = GetPreferencesPageId(),
			.Label = "Material Instance Editor" + (GetInstanceKey().empty() ? std::string{} : " [" + std::string(GetInstanceKey()) + "]"),
			.Keywords = "preview details parameters diagnostics panels",
			.Description = "Panel preferences for this material instance editor.",
			.Describe = [Weak = weak_from_this()](ISettingsForm& Form) {
				if (const auto Toolkit = std::dynamic_pointer_cast<FMaterialInstanceEditor>(Weak.lock()); Toolkit && Toolkit->IsEditorOpen())
					DescribeMaterialEditorPreferences(*Toolkit->ProfileSettings, Form);
			},
			.Reset = [Weak = weak_from_this()] {
				const auto Toolkit = std::dynamic_pointer_cast<FMaterialInstanceEditor>(Weak.lock());
				return Toolkit && Toolkit->IsEditorOpen() && ResetMaterialEditorPreferences(*Toolkit->ProfileSettings, false);
			}});
	}


	auto FMaterialInstanceEditor::OnClose() -> void
	{
		RequestDeactivate();
		Source = nullptr;
		ReleasePreview();
		ProfileSettings->Save();
		SettingsPage = {};
		FMonaAssetEditorToolkit::OnClose();
	}

	auto FMaterialInstanceEditor::GetPreferencesPageId() const -> std::string
	{
		return "editor.material." + FXxHash128::HashBuffer(GetPresentationRootKey(Workspace::RootKey)).ToString();
	}

	auto FMaterialInstanceEditor::ReleasePreview() -> void
	{
		ParameterPreview.reset();
		if (auto Current = std::exchange(Preview, {})) Current->SetVisible(false);
	}

	auto FMaterialInstanceEditor::SetError(std::string Message) -> void
	{
		ErrorMessage = std::move(Message);
		DURIN_ERROR("Material editor: {}", ErrorMessage);
	}

	class FMaterialInstanceEditor::MInspector final : public MVerticalBox
	{
		struct FRendering
		{
			FObjectKey Parent;
			FMaterialPropertyOverrides Overrides;
			FMaterialStaticProperties Properties;
			std::array<FObjectKey, 5> Sources;
			std::string Error;
			auto operator==(const FRendering&) const -> bool = default;
		};

		std::weak_ptr<FMaterialInstanceEditor> Owner;
		std::shared_ptr<MSizeBox> Details = MNew<MSizeBox>({});
		std::shared_ptr<MSizeBox> Parameters = MNew<MSizeBox>({});
		std::optional<FRendering> Rendering;
		FDelegateHandle FunctionChanged;
		std::vector<std::pair<FObjectKey, uint64>> Sources;

		// Package edits include inherited values that do not change the shader revision.
		auto SourcesChanged(const DMaterialInterface& Instance, bool Capture = false) -> bool
		{
			if (Capture) Sources.clear();
			size_t Index = 0;
			for (auto* Asset = &Instance; IsValid(Asset) && Index < MaterialMaximumParentDepth; Asset = Asset->GetParent(), ++Index)
			{
				const auto* Package = Asset->GetPackage();
				const std::pair<FObjectKey, uint64> Source{FObjectKey(Asset), Package ? Package->GetModificationRevision() : 0};
				if (Capture) Sources.push_back(Source);
				else if (Index >= Sources.size() || Sources[Index] != Source) return true;
			}
			return Index != Sources.size();
		}

		auto Guard(const std::shared_ptr<MVerticalBox>& Panel)
		{
			return [Weak = std::weak_ptr(std::static_pointer_cast<MInspector>(shared_from_this())),
				Section = std::weak_ptr(Panel)]() -> std::shared_ptr<FMaterialInstanceEditor> {
				auto Self = Weak.lock();
				auto Row = Section.lock();
				if (!Self || !Row || !Row->IsMounted()) return {};
				auto Editor = Self->Owner.lock();
				if (!Editor || !Editor->IsActiveEditor() || Editor->IsReadOnly() || !Editor->Source || !Editor->Parameters
					|| Editor->Parameters->GetInstance() != Editor->Source.Get()
					|| Self->SourcesChanged(*Editor->Source)) return {};
				return Editor;
			};
		}

		auto BuildRendering(DMaterialInstance& Instance, const FRendering& State) -> void
		{
			auto Panel = MNew<MVerticalBox>({});
			auto Current = Guard(Panel);
			auto Error = [Current](std::string Message) { if (auto Self = Current()) Self->SetError(std::move(Message)); };
			Panel->AddSlot({.Content = Controls::Reference("Parent", DMaterialInterface::StaticClass(), Instance.GetParent(), [Current](DObject* Parent) {
				auto Self = Current();
				if (!Self) return false;
				auto* Target = Self->Source.Get();
				auto Handle = PropertyEditor::MakePropertyHandle(*Target, "Parent");
				if (Handle->SetValue(FObjectKey(Parent)) == PropertyEditor::FPropertyAccess::Success) return true;
				Self->SetError(Handle->GetLastError());
				return false;
			}, Error)});

			Panel->AddSlot({.Content = MNew<MLabel>({.Text = "Rendering overrides", .Role = &FMonaStyles::Heading})});
			auto Overrides = State.Overrides;
			auto Commit = [Current](FMaterialPropertyOverrides Next) {
				auto Self = Current();
				if (!Self) return false;
				auto* Target = Self->Source.Get();
				auto Handle = PropertyEditor::MakePropertyHandle(*Target, "PropertyOverrides");
				if (Handle->SetValue(Next) == PropertyEditor::FPropertyAccess::Success)
				{
					// Matching the inherited value can change the override without changing shader inputs.
					if (auto Inspector = Self->Inspector.lock()) Inspector->RequestWidgetUpdate();
					return true;
				}
				Self->SetError(Handle->GetLastError());
				return false;
			};
			if (!State.Error.empty()) Panel->AddSlot({.Content = MNew<MWrappedLabel>({.Text = State.Error})});
			auto Add = [&](size_t Index, std::string Label, auto Flag, auto Member, std::vector<std::string> Options = {}) {
				using T = std::remove_cvref_t<decltype(Overrides.Values.*Member)>;
				const T Value = (Overrides.*Flag || !State.Error.empty() ? Overrides.Values : State.Properties).*Member;
				auto Row = MNew<MHorizontalBox>({});
				auto Toggle = MNew<MCheckBox>({.Caption = Label, .IsChecked = Overrides.*Flag, .OnChanged = [=](bool Enabled) mutable {
					Overrides.*Flag = Enabled;
					Commit(Overrides);
				}});
				Toggle->SetName(FName("Override " + Label));
				Row->AddSlot({.Content = Toggle, .Placement = FMonaBoxSize::Fill()});
				auto Write = [=](auto Next) mutable {
					Overrides.Values.*Member = static_cast<T>(Next);
					return Commit(Overrides);
				};
				std::shared_ptr<MWidget> Field;
				if constexpr (std::same_as<T, bool>) Field = MNew<MCheckBox>({.Caption = "Enabled", .IsChecked = Value, .OnChanged = Write});
				else if constexpr (std::is_enum_v<T>) Field = Controls::Choice(Label, Options, size_t(Value), Write);
				else Field = Controls::Number("", Value, Write);
				Field->SetEnabled(Overrides.*Flag);
				Row->AddSlot({.Content = Field, .Placement = FMonaBoxSize::Fill()});
				Panel->AddSlot({.Content = Row});
				if (State.Error.empty() && !(Overrides.*Flag))
					if (auto* Source = State.Sources[Index].ResolveObjectPtr())
						Panel->AddSlot({.Content = MNew<MLabel>({.Text = "Inherited from " + Source->GetName(), .Role = &FMonaStyles::Caption})});
			};
			using O = FMaterialPropertyOverrides;
			using V = decltype(Overrides.Values);
			Add(0, "Blend mode", &O::bOverrideBlendMode, &V::BlendMode, {"Opaque", "Masked", "Translucent"});
			Add(1, "Shading model", &O::bOverrideShadingModel, &V::ShadingModel, {"Default lit", "Unlit", "Clear coat", "Single layer water"});
			Add(2, "Mask threshold", &O::bOverrideOpacityMaskThreshold, &V::OpacityMaskThreshold);
			Add(3, "Two sided", &O::bOverrideTwoSided, &V::bTwoSided);
			Add(4, "Depth write", &O::bOverrideDepthWritePolicy, &V::DepthWritePolicy, {"Automatic", "Enabled", "Disabled"});
			Details->SetContent(Panel);
		}

		auto BuildParameters(FMaterialInstanceEditor& Editor) -> void
		{
			auto Panel = MNew<MVerticalBox>({});
			auto Current = Guard(Panel);
			auto Error = [Current](std::string Message) { if (auto Self = Current()) Self->SetError(std::move(Message)); };
			Panel->AddSlot({.Content = MNew<MLabel>({.Text = "Parameters", .Role = &FMonaStyles::Heading})});
			const auto& Entries = Editor.Parameters->GetEntries();
			FMaterialParameterGroup Root;
			for (size_t Index = 0; Index < Entries.size(); ++Index) AddParameterToGroupTree(Root, Entries[Index], Index);
			auto AddEntry = [&](const FMaterialParameterPanelEntry& Entry) {
				auto Label = Entry.ParameterInfo.Name.ToString();
				if (Entry.bOrphan)
				{
					Panel->AddSlot({.Content = MNew<MButton>({.Caption = "Remove orphan " + Label, .OnClick = [Current, Entry, Error] {
						if (auto Self = Current()) Self->Parameters->RemoveOrphan(Error, Entry);
					}})});
					return;
				}
				if (!Entry.Definition) return;
				if (!Entry.Definition->DisplayName.empty()) Label = Entry.Definition->DisplayName;
				auto Toggle = MNew<MCheckBox>({.Caption = Label, .IsChecked = Entry.bHasLocalOverride, .OnChanged = [Current, Entry, Error](bool Enabled) {
					if (auto Self = Current()) Self->Parameters->SetOverrideEnabled(Error, Entry, Enabled);
				}});
				Toggle->SetEnabled(Entry.bCanOverride);
				Panel->AddSlot({.Content = Toggle});
				if (Entry.Definition && !Entry.Definition->DeclarationPath.empty())
					Panel->AddSlot({.Content = MNew<MLabel>({.Text = "Declared in " + Entry.Definition->DeclarationPath})});
				if (!Entry.bHasLocalOverride && Entry.Source)
					Panel->AddSlot({.Content = MNew<MLabel>({.Text = "Inherited from " + Entry.Source->GetName()})});
				auto Fields = MNew<MVerticalBox>({});
				Controls::Parameter(*Fields, *Entry.Definition, Entry.Value, [Current, Entry, Error](auto Value) {
					auto Self = Current();
					return Self && Self->Parameters->SubmitValueEdit(Error, Entry, Value);
				}, Error, Editor.ParameterPreview);
				Fields->SetEnabled(Entry.bHasLocalOverride);
				Panel->AddSlot({.Content = Fields});
			};
			auto AddGroup = [&](auto& Visit, const FMaterialParameterGroup& Group) -> void {
				if (!Group.Path.empty()) Panel->AddSlot({.Content = MNew<MLabel>({.Text = Group.Path, .Role = &FMonaStyles::Heading})});
				for (const auto Index : Group.EntryIndices) AddEntry(Entries[Index]);
				for (const auto& Child : Group.Children) Visit(Visit, Child);
			};
			AddGroup(AddGroup, Root);
			Parameters->SetContent(Panel);
		}

		auto OnRootChanged() -> void override { RequestWidgetUpdate(); }

		auto OnWidgetUpdate() -> void override
		{
			auto Editor = Owner.lock();
			auto* Instance = Editor ? Editor->Source.Get() : nullptr;
			if (!Instance || Editor->Inspector.lock().get() != this) return;
			auto& Model = Editor->Parameters;
			const bool Changed = !Rendering || !Model || Model->GetInstance() != Instance;
			SourcesChanged(*Instance, true);
			if (Changed) Model = std::make_shared<FMaterialParameterPanelModel>(Instance);
			else Model->Refresh();

			FResolvedMaterialProperties Resolved;
			auto Result = ResolveMaterialProperties(*Instance, Resolved);
			FRendering Next{FObjectKey(Instance->GetParent()), Instance->GetPropertyOverrides(), Resolved.Properties,
				Resolved.Sources, Result ? std::string{} : Result.error()};
			if (Changed || Rendering != Next)
			{
				Rendering = std::move(Next);
				BuildRendering(*Instance, *Rendering);
			}
			Editor->ParameterPreview = std::make_shared<FMaterialParameterPreview>(Instance);
			BuildParameters(*Editor);
		}

	public:
		auto CheckRevision(const DMaterialInstance& Instance, bool Reloaded) -> void
		{
			if (Reloaded || SourcesChanged(Instance)) RequestWidgetUpdate();
		}

		~MInspector() override { GetMaterialFunctionChangedEvent().Remove(FunctionChanged); }

		auto Initialize(std::weak_ptr<FMaterialInstanceEditor> Weak) -> void
		{
			Owner = Weak;
			FunctionChanged = GetMaterialFunctionChangedEvent().AddLambda([Weak](const DMaterialFunctionInterface&) {
				if (auto Editor = Weak.lock())
					if (auto Panel = Editor->Inspector.lock()) Panel->RequestWidgetUpdate();
			});
			SetEnabled(TAttribute<bool>::CreateLambda([Weak] { auto E = Weak.lock(); return E && !E->IsReadOnly(); }));
			Details->SetCollapsed(TAttribute<bool>::CreateLambda([Weak] { auto E = Weak.lock(); return !E || !E->ProfileSettings->bDetailsVisible; }));
			Parameters->SetCollapsed(TAttribute<bool>::CreateLambda([Weak] { auto E = Weak.lock(); return !E || !E->ProfileSettings->bParametersVisible; }));
			AddSlot({.Content = Details});
			AddSlot({.Content = Parameters});
		}
	};

	auto FMaterialInstanceEditor::CreatePanels() -> FAssetEditorPanels
	{
		const auto Weak = std::weak_ptr(std::static_pointer_cast<FMaterialInstanceEditor>(shared_from_this()));
		auto Scroll = MNew<MScrollBox>({});
		Scroll->AddSlot({.Content = Diagnostics = MNew<MWrappedLabel>({.Text = ""})});
		auto Panel = std::make_shared<MInspector>();
		Panel->Initialize(Weak);
		Inspector = Panel;
		Scroll->AddSlot({.Content = Panel});
		auto Bar = Controls::Toolbar(Weak);
		Bar->AddSlot({.Content = MNew<MButton>({.Caption = "Compile", .OnClick = [Weak] {
			if (auto Self = Weak.lock(); Self && Self->IsActiveEditor() && Self->Source)
				RequestMaterialRecompile(*Self->Source);
		}})});
		Bar->AddSlot({.Content = MNew<MButton>({.Caption = "Cancel compile", .OnClick = [Weak] {
			if (auto Self = Weak.lock(); Self && Self->IsActiveEditor() && Self->Source)
				Self->Source->CancelEditCompilation();
		}})});
		Bar->AddSlot({.Content = MNew<MButton>({.Caption = "Preferences", .OnClick = [Weak] {
			if (auto Self = Weak.lock(); Self && Self->IsActiveEditor())
				FEditorSettingsRegistry::Get().RequestOpen(Self->GetPreferencesPageId());
		}})});
		return {Bar, PreviewSlot = MNew<MSizeBox>({}), Status = MNew<MLabel>({.Text = ""}), Scroll};
	}

	auto FMaterialInstanceEditor::Tick(float DeltaSeconds) -> void
	{
		FMonaAssetEditorToolkit::Tick(DeltaSeconds);
		auto* Asset = GetPresentedAsset();
		auto* Instance = Source.Get();
		if (!Instance || Instance != Asset)
		{
			if (Preview) Preview->SetVisible(false);
			return;
		}
		if (auto Panel = Inspector.lock()) Panel->CheckRevision(*Instance, !Parameters);
		if (ProfileSettings->bPreviewVisible && !Preview)
		{
			Preview = std::make_shared<FMaterialPreview>(GetWindowId());
			PreviewSlot->SetContent(Preview->CreateWidget());
		}
		PreviewSlot->SetCollapsed(!ProfileSettings->bPreviewVisible);
		if (ProfileSettings->bPreviewVisible) Preview->SetMaterial(ParameterPreview ? ParameterPreview->Resolve(Instance) : Instance);
		else if (Preview) Preview->SetVisible(false);
		std::string Message;
		for (const auto& Diagnostic : Instance->GetMaterialResourceDiagnostics()) Message += Diagnostic.Message + "\n";
		Diagnostics->SetText(Message);
		Diagnostics->SetCollapsed(Message.empty());
		std::string State = OnIsAssetDirty(*Asset) ? "Unsaved changes" : "Saved";
		if (Instance->HasPendingCompilation()) State += "   Compiling";
		else if (const auto* Owner = Instance->ResolveShaderResourceOwner(); Owner && Owner->HasScheduledEdits()) State += "   Compile scheduled";
		Status->SetText(ErrorMessage.empty() ? State : ErrorMessage);
	}
}
