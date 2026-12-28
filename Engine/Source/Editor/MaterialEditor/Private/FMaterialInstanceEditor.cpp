#include "FMaterialInstanceEditor.h"
#include "Widgets/MaterialControls.h"

#include "Asset/Asset.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/ObjectGraphReplacement.h"
#include "DObject/Package.h"
#include "MaterialEditorUI.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Settings/MaterialEditorProfileSettings.h"
#include "Subsystems/AssetEditorSubsystem.h"
#include "Widgets/MaterialParameterPanelModel.h"
#include "Widgets/MaterialPreview.h"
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

	auto FMaterialInstanceEditor::RequestDeactivate() -> bool
	{
		return FinishParameterEdit(true);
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
		return FinishParameterEdit(false) && IsEditorOpen() && Source.Get() == Target.Get()
			&& EditorSession.Save(Target.Get(), {}, [this](std::string Message) { SetError(std::move(Message)); });
	}

	auto FMaterialInstanceEditor::OnDiscardAsset(DObject& Object) -> bool
	{
		return RequestDeactivate() && EditorSession.Discard(&Object, {},
			[this](std::string Message) { SetError(std::move(Message)); });
	}

	auto FMaterialInstanceEditor::GetOwnedEditingObjects() const -> std::optional<std::vector<DObject*>>
	{
		auto* Instance = Source.Get();
		return IsValid(Instance) ? std::vector<DObject*>{Instance} : std::vector<DObject*>{};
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
		FMonaAssetEditorToolkit::PostInitAssetEditor();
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
				return Toolkit && Toolkit->IsEditorOpen() && ResetMaterialEditorPreferences(*Toolkit->ProfileSettings);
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

	auto FMaterialInstanceEditor::FinishParameterEdit(bool bCancel) -> bool
	{
		const FPropertyViewContext Context = MakePropertyViewContext();
		return PropertyView.FinishActiveEdit(&Context, bCancel ? PropertyEditor::EEditEndReason::Cancel : PropertyEditor::EEditEndReason::Commit);
	}

	auto FMaterialInstanceEditor::MakePropertyViewContext() -> FPropertyViewContext
	{
		return {
			.ReportError = [this](std::string Error) { SetError(std::move(Error)); },
		};
	}

	auto FMaterialInstanceEditor::SetError(std::string Message) -> void
	{
		ErrorMessage = std::move(Message);
		DURIN_ERROR("Material editor: {}", ErrorMessage);
	}

	auto FMaterialInstanceEditor::CreatePanels() -> FAssetEditorPanels
	{
		const auto Weak = std::weak_ptr(std::static_pointer_cast<FMaterialInstanceEditor>(shared_from_this()));
		auto Scroll = std::make_shared<MScrollBox>();
		Scroll->AddChild(Diagnostics = std::make_shared<MWrappedLabel>(""));
		Measure = MButton::Create("Measure source size", [Weak] {
			if (auto Self = Weak.lock(); Self && Self->IsActiveEditor()) Self->Statistics.RequestSourceSize();
		});
		Scroll->AddChild(Measure);
		Scroll->AddChild(InspectorSlot = std::make_shared<MSizeBox>());
		auto Bar = Controls::Toolbar(Weak);
		Bar->AddChild(MButton::Create("Compile", [Weak] {
			if (auto Self = Weak.lock(); Self && Self->IsActiveEditor() && Self->Source)
				RequestMaterialRecompile(*Self->Source);
		}));
		Bar->AddChild(MButton::Create("Cancel compile", [Weak] {
			if (auto Self = Weak.lock(); Self && Self->IsActiveEditor() && Self->Source)
				Self->Source->CancelEditCompilation();
		}));
		Bar->AddChild(MButton::Create("Preferences", [Weak] {
			if (auto Self = Weak.lock(); Self && Self->IsActiveEditor())
				FEditorSettingsRegistry::Get().RequestOpen(Self->GetPreferencesPageId());
		}));
		return {Bar, PreviewSlot = std::make_shared<MSizeBox>(), Status = std::make_shared<MLabel>(""), Scroll};
	}

	auto FMaterialInstanceEditor::SuspendPreview() -> void
	{
		if (Preview) Preview->SetVisible(false);
	}

	auto FMaterialInstanceEditor::UpdatePanels(DObject& Asset) -> void
	{
		auto* Instance = Source.Get();
		if (!Instance || Instance != &Asset) return;
		if (ProfileSettings->bPreviewVisible && !Preview)
		{
			Preview = std::make_shared<FMaterialPreview>(GetWindowId());
			PreviewSlot->SetContent(Preview->CreateWidget());
		}
		PreviewSlot->SetCollapsed(!ProfileSettings->bPreviewVisible);
		if (ProfileSettings->bPreviewVisible) Preview->SetMaterial(ParameterPreview ? ParameterPreview->Resolve(Instance) : Instance);
		else SuspendPreview();
		std::string Message;
		Measure->SetCollapsed(!ProfileSettings->bDiagnosticsVisible);
		if (ProfileSettings->bDiagnosticsVisible) Message = Statistics.Describe(*Instance);
		for (auto& Diagnostic : Instance->GetMaterialResourceDiagnostics()) Message += "\n" + Diagnostic.Message;
		Diagnostics->SetText(Message);
		Diagnostics->SetCollapsed(Message.empty());
		std::string State = OnIsAssetDirty(Asset) ? "Unsaved changes" : "Saved";
		if (Instance->GetMaterialResourceStatus().State == EMaterialResourceState::Preparing || Instance->HasScheduledEdits()) State += "   Compiling";
		Status->SetText(ErrorMessage.empty() ? State : ErrorMessage);
		if (ShownPreferences == ProfileSettings->Preferences() && Parameters && !Parameters->NeedsRefresh() && ContentRevision == Instance->GetMaterialContentRevision()) return;
		ShownPreferences = ProfileSettings->Preferences();
		ContentRevision = Instance->GetMaterialContentRevision();
		if (!Parameters || Parameters->GetInstance() != Instance) Parameters = std::make_shared<FMaterialParameterPanelModel>(Instance);
		else Parameters->Refresh();
		++RowRevision;
		ParameterPreview = std::make_shared<FMaterialParameterPreview>(Instance);
		const auto Current = [Weak = std::weak_ptr(std::static_pointer_cast<FMaterialInstanceEditor>(shared_from_this())),
			Revision = RowRevision]() -> std::shared_ptr<FMaterialInstanceEditor> {
			auto Self = Weak.lock();
			if (!Self || Revision != Self->RowRevision || !Self->Parameters || Self->Parameters->NeedsRefresh() || !Self->IsActiveEditor()
				|| Self->IsReadOnly() || !Self->Source || Self->ContentRevision != Self->Source->GetMaterialContentRevision()) return {};
			return Self;
		};
		auto Body = std::make_shared<MVerticalBox>();
		auto Panel = std::make_shared<MVerticalBox>();
		Panel->SetCollapsed(!ProfileSettings->bDetailsVisible);
		Body->AddChild(Panel);
		auto Error = [Current](std::string Message) { if (auto Self = Current()) Self->SetError(std::move(Message)); };
		Panel->AddChild(Controls::Reference("Parent", DMaterialInterface::StaticClass(), Instance->GetParent(), [Current](DObject* Parent) {
			auto Self = Current();
			if (!Self) return false;
			auto* Target = Self->Source.Get();
			auto* Property = Target->GetClass()->FindPropertyByName(FName("Parent"));
			return Property && Self->PropertyView.SubmitPropertyValueEdit(Self->MakePropertyViewContext(),
				FPropertyEditTarget::ForMember(Target, Property), [Parent](FProperty* Field, void* Container, uint32 Index) {
					static_cast<FObjectProperty*>(Field)->SetObjectPropertyValue(Container, Parent, Index);
				}, false);
		}, Error));

		Panel->AddChild(std::make_shared<MLabel>("Rendering overrides", &FMonaStyles::Heading));
		auto Overrides = Instance->GetPropertyOverrides();
		auto Commit = [Current](FMaterialPropertyOverrides Next) {
			auto Self = Current();
			if (!Self) return false;
			auto* Target = Self->Source.Get();
			auto* Property = Target->GetClass()->FindPropertyByName(FName("PropertyOverrides"));
			return Property && Self->PropertyView.SubmitPropertyValueEdit(Self->MakePropertyViewContext(),
				FPropertyEditTarget::ForMember(Target, Property), [Next](FProperty* Field, void* Container, uint32 Index) {
					*Field->ContainerPtrToValuePtr<FMaterialPropertyOverrides>(Container, Index) = Next;
				}, false);
		};
		FResolvedMaterialProperties Resolved;
		auto Result = ResolveMaterialProperties(*Instance, Resolved);
		if (!Result) Panel->AddChild(std::make_shared<MWrappedLabel>(Result.error()));
		auto Add = [&](size_t Index, std::string Label, auto Flag, auto Member, std::vector<std::string> Options = {}) {
			using T = std::remove_cvref_t<decltype(Overrides.Values.*Member)>;
			const T Value = (Overrides.*Flag || !Result ? Overrides.Values : Resolved.Properties).*Member;
			auto Row = std::make_shared<MHorizontalBox>();
			auto Toggle = MCheckBox::Create(Label, Overrides.*Flag, [=](bool Enabled) mutable {
				Overrides.*Flag = Enabled;
				Commit(Overrides);
			});
			Toggle->SetName(FName("Override " + Label));
			Row->AddChild(Toggle, FMonaBoxSize::Fill());
			auto Write = [=](auto Next) mutable {
				Overrides.Values.*Member = static_cast<T>(Next);
				return Commit(Overrides);
			};
			std::shared_ptr<MWidget> Field;
			if constexpr (std::same_as<T, bool>) Field = MCheckBox::Create("Enabled", Value, Write);
			else if constexpr (std::is_enum_v<T>) Field = Controls::Choice(Label, Options, size_t(Value), Write);
			else Field = Controls::Number("", Value, Write);
			Field->SetEnabled(Overrides.*Flag);
			Row->AddChild(Field, FMonaBoxSize::Fill());
			Panel->AddChild(Row);
			if (Result && !(Overrides.*Flag))
				if (auto* Owner = Resolved.Sources[Index].ResolveObjectPtr())
					Panel->AddChild(std::make_shared<MLabel>("Inherited from " + Owner->GetName(), &FMonaStyles::Caption));
		};
		using O = FMaterialPropertyOverrides;
		using V = decltype(Overrides.Values);
		Add(0, "Blend mode", &O::bOverrideBlendMode, &V::BlendMode, {"Opaque", "Masked", "Translucent"});
		Add(1, "Shading model", &O::bOverrideShadingModel, &V::ShadingModel, {"Default lit", "Unlit", "Clear coat", "Single layer water"});
		Add(2, "Mask threshold", &O::bOverrideOpacityMaskThreshold, &V::OpacityMaskThreshold);
		Add(3, "Two sided", &O::bOverrideTwoSided, &V::bTwoSided);
		Add(4, "Depth write", &O::bOverrideDepthWritePolicy, &V::DepthWritePolicy, {"Automatic", "Enabled", "Disabled"});

		Panel = std::make_shared<MVerticalBox>();
		Panel->SetCollapsed(!ProfileSettings->bParametersVisible);
		Body->AddChild(Panel);
		Panel->AddChild(std::make_shared<MLabel>("Parameters", &FMonaStyles::Heading));
		const auto& Entries = Parameters->GetEntries();
		FMaterialParameterGroup Root;
		for (size_t Index = 0; Index < Entries.size(); ++Index) AddParameterToGroupTree(Root, Entries[Index], Index);
		auto AddEntry = [&](const FMaterialParameterPanelEntry& Entry) {
			auto Label = Entry.ParameterInfo.Name.ToString();
			if (Entry.bOrphan)
			{
				Panel->AddChild(MButton::Create("Remove orphan " + Label, [Current, Entry] {
					if (auto Self = Current()) Self->Parameters->RemoveOrphan(Self->PropertyView, Self->MakePropertyViewContext(), Entry);
				}));
				return;
			}
			if (!Entry.Definition) return;
			if (!Entry.Definition->DisplayName.empty()) Label = Entry.Definition->DisplayName;
			auto Toggle = MCheckBox::Create(Label, Entry.bHasLocalOverride, [Current, Entry](bool Enabled) {
				if (auto Self = Current()) Self->Parameters->SetOverrideEnabled(Self->PropertyView, Self->MakePropertyViewContext(), Entry, Enabled);
			});
			Toggle->SetEnabled(Entry.bCanOverride);
			Panel->AddChild(Toggle);
			if (!Entry.bHasLocalOverride && Entry.Source)
				Panel->AddChild(std::make_shared<MLabel>("Inherited from " + Entry.Source->GetName()));
			auto Fields = std::make_shared<MVerticalBox>();
			Controls::Parameter(*Fields, *Entry.Definition, Entry.Value, [Current, Entry](auto Value) {
				auto Self = Current();
				return Self && Self->Parameters->SubmitValueEdit(Self->PropertyView, Self->MakePropertyViewContext(), Entry, Value, false);
			}, Error, ParameterPreview);
			Fields->SetEnabled(Entry.bHasLocalOverride);
			Panel->AddChild(Fields);
		};
		auto AddGroup = [&](auto& Visit, const FMaterialParameterGroup& Group) -> void {
			if (!Group.Path.empty()) Panel->AddChild(std::make_shared<MLabel>(Group.Path, &FMonaStyles::Heading));
			for (const auto Index : Group.EntryIndices) AddEntry(Entries[Index]);
			for (const auto& Child : Group.Children) Visit(Visit, Child);
		};
		AddGroup(AddGroup, Root);
		Body->SetEnabled(!IsReadOnly());
		InspectorSlot->SetContent(Body);
	}
}
