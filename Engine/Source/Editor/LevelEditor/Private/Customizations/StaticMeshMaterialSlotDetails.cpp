#include "StaticMeshMaterialSlotDetails.h"
#include "PropertyEditor/DetailRowLayout.h"
#include "Profiling/Profiling.h"

#include "Components/StaticMeshComponent.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "EditorIcons.h"
#include "LevelEditorCustomizations.h"
#include "Materials/Material.h"
#include "Materials/MaterialInterface.h"
#include "Misc/AssertionMacros.h"
#include "PropertyEditor/PropertyHandle.h"
#include "PropertyEditor/MObjectReference.h"
#include "Widgets/MControls.h"
#include "StaticMesh/StaticMesh.h"

namespace Durin::LevelEditor
{
	namespace
	{
		auto FindOverridesProperty(DStaticMeshComponent* Component) -> FArrayProperty*
		{
			FProperty* Property = Component ? Component->GetClass()->FindPropertyByName("OverrideMaterials") : nullptr;
			return Property && Property->GetKind() == DurinCodeGen::EPropertyGenFlags::Array
				? static_cast<FArrayProperty*>(Property) : nullptr;
		}

		auto TrimScratchOverrides(const FArrayProperty& Property, void* Container, uint32 ArrayIndex) -> void
		{
			const auto* ObjectProperty = static_cast<const FObjectProperty*>(Property.GetInner());
			uint64 Count = Property.Num(Container, ArrayIndex);
			while (Count > 0)
			{
				const void* Element = Property.GetElementPtr(Container, Count - 1, ArrayIndex);
				if (ObjectProperty->GetObjectPropertyValue(Element) != nullptr) break;
				--Count;
			}
			const auto Resized = Property.Resize(Container, Count, ArrayIndex);
			requiref(Resized.has_value(), "Failed to trim material overrides: {}", ToString(Resized.error()));
		}

		struct FMaterialInputs
		{
			FObjectKey Mesh;
			uint64 Slots = 0;
			uint64 Overrides = 0;
			auto operator==(const FMaterialInputs&) const -> bool = default;
		};

		auto MaterialInputs(const DStaticMeshComponent* Component) -> FMaterialInputs
		{
			if (!Component) return {};
			auto* Mesh = Component->GetStaticMesh();
			return {FObjectKey(Mesh), Mesh ? Mesh->GetMaterialSlotsRevision() : 0, Component->GetMaterialOverridesRevision()};
		}

		class MMaterialsHeader final : public MHorizontalBox
		{
		public:
			struct FArguments { std::string Title; };
			auto Construct(FArguments Args) -> void
			{
				AddSlot({.Content = MNew<MEllipsisLabel>({.Text = std::move(Args.Title)}), .Placement = FMonaBoxSize::Fill(), .Layout = {.Vertical = EMonaAlign::Center}});
			}

			auto AddReset(std::function<void()> Execute) -> std::shared_ptr<MButton>
			{
				auto Content = MNew<MHorizontalBox>({});
				Content->AddSlot({.Content = MNew<MImage>({.Brush = EditorIcon(EEditorIcon::Reset)}), .Layout = {.Vertical = EMonaAlign::Center}});
				Caption = MNew<MLabel>({.Text = "Reset All", .Role = &FMonaStyles::Caption});
				Content->AddSlot({.Content = Caption, .Layout = {.Padding = {.Left = 4}, .Vertical = EMonaAlign::Center}});
				auto Button = MNew<MButton>({.OnClick = std::move(Execute), .Content = Content,
					.Layout = {.Padding = {4, 1, 4, 1}}, .OnHoverChanged = [Label = Caption](bool Hovered) {
						Label->SetStyleRole(Hovered ? &FMonaStyles::Status : &FMonaStyles::Caption);
					}});
				Button->SetStyleRole(&FMonaStyles::Tool);
				Button->SetName("ClearMaterialOverrides");
				Button->SetToolTipText("Clear All Material Overrides");
				AddSlot({.Content = Button, .Layout = {.Vertical = EMonaAlign::Center}});
				return Button;
			}

		private:
			auto HasDynamicChildren() const -> bool override { return bool(Caption); }
			auto UpdateChildrenAfterLayout() -> void override
			{
				const bool Compact = GetArrangedGeometry().GetLocalSize().x < 220.f;
				if (Caption && Caption->IsCollapsed() != Compact) Caption->SetCollapsed(Compact);
			}

			std::shared_ptr<MLabel> Caption;
		};

		// Adds resolved material-slot editing to static-mesh component details.
		class FStaticMeshComponentDetailsCustomization final : public IDetailCustomization
		{
		public:
			auto CustomizeDetails(IDetailLayoutBuilder& Builder) -> void override
			{
				AddRows(Builder, Cast<DStaticMeshComponent>(Builder.GetObject()), "Static Mesh");
			}

			static auto AddRows(IDetailLayoutBuilder& Builder, DStaticMeshComponent* Component, std::string_view Category) -> void
			{
				if (!Component) return;
				Builder.HideProperty(PropertyEditor::MakePropertyHandle(*Component, "OverrideMaterials"));

				auto SearchKeywords = [Component] {
					const FStaticMeshMaterialSlotDetailsModel Model(Component);
					auto Keywords = std::format("Materials Material Slots {} {}", Component->GetName(), Component->GetClass()->GetQualifiedName());
					for (const FStaticMeshMaterialSlotDetailsEntry& Entry : Model.GetCurrentEntries())
					{
						Keywords += ' ';
						Keywords += Entry.SearchKeywords;
					}
					return Keywords;
				};
				auto& Row = Category.empty() ? Builder.AddCustomRow({}, std::move(SearchKeywords))
					: Builder.EditCategory(Category, "Static Mesh").AddCustomRow({}, std::move(SearchKeywords));
				const TWeakObjectPtr<DStaticMeshComponent> Weak(Component);
				Row.SetSearchValidator([Weak, Last = MaterialInputs(Component)]() mutable {
					const auto Now = MaterialInputs(Weak.Get());
					return std::exchange(Last, Now) == Now;
				});
				Row.WholeRowContent([Weak](const FDetailWidgetContext& Context) {
					struct MSlotHost final : MSizeBox
					{
						TMonaAttribute<std::optional<FMaterialInputs>, EMonaInvalidateWidgetReason::None> Materials;
						FSlotRows Rows;
					};
					auto Host = std::make_shared<MSlotHost>();
					Host->Materials.Assign(*Host, TAttribute<std::optional<FMaterialInputs>>::CreateLambda([Weak] {
						return MaterialInputs(Weak.Get());
					}), [Weak, Context, Box = Host.get()](const auto& Inputs) {
						if (auto* Live = Weak.Get(); Live && Context.IsCurrent())
							Box->Rows.Apply(*Box, *Live, *Inputs, Context);
					});
					return Host;
				}).MultiObjectContent("StaticMesh.Materials", *Component, BuildCommonMaterials);
			}

		private:
			// Clearing authored overrides is independent of slot ordering. Slot pickers remain
			// single-component controls until an unambiguous correspondence exists.
			static auto BuildCommonMaterials(const FDetailWidgetContext& Context) -> std::shared_ptr<MWidget>
			{
				std::vector<DObject*> Components;
				for (const auto& Weak : Context.Objects) Components.push_back(Weak.Get());
				auto Handle = PropertyEditor::MakePropertyHandle(Components, "OverrideMaterials");
				auto Array = Handle ? Handle->AsArray() : nullptr;
				if (!Array) return MNew<MEllipsisLabel>({.Text = "Material overrides unavailable"});
				struct MOverrideHost final : MSizeBox
				{
					TMonaAttribute<std::optional<bool>, EMonaInvalidateWidgetReason::None> HasOverrides;
				};
				auto Host = std::make_shared<MOverrideHost>();
				Host->HasOverrides.Assign(*Host, TAttribute<std::optional<bool>>::CreateLambda([Objects = Context.Objects] {
					return std::ranges::any_of(Objects, [](const auto& Weak) {
						auto* Component = Cast<DStaticMeshComponent>(Weak.Get());
						return Component && !Component->GetOverrideMaterials().empty();
					});
				}), [Box = Host.get(), Array, Handle, Context](std::optional<bool> Any) {
					if (!*Any)
					{
						Box->SetContent(MNew<MEllipsisLabel>({.Text = "No material overrides"}));
						return;
					}
					auto Header = MNew<MMaterialsHeader>({"Materials"});
					if (!Context.bReadOnly && Handle->IsEditable())
						Header->AddReset([Array, Prepare = Context.PrepareWrite, Error = Context.ReportError] {
							if (!Prepare || !Prepare()) return;
							if (auto Result = Array->EmptyArray(); !Result && Error) Error(Result.error());
						});
					else Header->AddSlot({.Content = MNew<MLabel>({.Text = "Overrides (read only)", .Role = &FMonaStyles::Caption})});
					Box->SetContent(Header);
				});
				return Host;
			}

			struct FSlotRows
			{
				struct FRow
				{
					std::shared_ptr<MEllipsisLabel> ReadOnlyLabel;
					std::shared_ptr<PropertyEditor::MObjectReference> Picker;
				};
				std::vector<FRow> Rows;
				std::shared_ptr<MButton> Clear;
				std::shared_ptr<FMaterialInputs> Displayed;

				auto Apply(MSizeBox& Host, DStaticMeshComponent& Component, FMaterialInputs Inputs,
					const FDetailWidgetContext& Context) -> void
				{
					using namespace PropertyEditor;
					const FStaticMeshMaterialSlotDetailsModel Model(&Component, false);
					const auto& Entries = Model.GetCurrentEntries();
					if (!Displayed || Displayed->Mesh != Inputs.Mesh || Rows.size() != Entries.size()
						|| Displayed->Slots != Inputs.Slots)
					{
						// A reordered or replaced mesh retires the old slot actions. Overrides
						// keep the existing pickers, including open searches and keyboard focus.
						Rows.clear();
						Clear.reset();
						Displayed = std::make_shared<FMaterialInputs>(Inputs);
						auto Box = MNew<MVerticalBox>({});
						auto Header = MNew<MMaterialsHeader>({std::format("Materials ({})", Entries.size())});
						Box->AddSlot({.Content = Header});
						auto Slots = MNew<MVerticalBox>({});
						Box->AddSlot({.Content = Slots});
						if (Entries.empty())
							Slots->AddSlot({.Content = MNew<MWrappedLabel>({.Text = Model.HasMesh() ? "The assigned static mesh has no available material slots."
								: "Assign a static mesh to edit its material slots."})});
						const TWeakObjectPtr<DStaticMeshComponent> Weak(&Component);
						auto Current = [Weak, State = std::weak_ptr(Displayed), Valid = Context.IsCurrent] {
							auto Snapshot = State.lock();
							return Snapshot && Valid() && Weak.IsValid() && *Snapshot == MaterialInputs(Weak.Get());
						};
						auto Submit = [Weak, Current, Prepare = Context.PrepareWrite, Error = Context.ReportError](auto Edit) {
							if (!Current() || !Prepare() || !Current()) return false;
							const FStaticMeshMaterialSlotDetailsModel Live(Weak.Get(), false);
							return Edit(Live, Error);
						};
						for (const auto& Entry : Entries)
						{
							auto& Row = Rows.emplace_back();
							if (Entry.SlotIndex != 0)
								Slots->AddSlot({.Content = MNew<MSeparator>({}), .Placement = {.Limits = {1, 1}}});
							const FName Slot = Component.GetStaticMesh()->GetMaterialSlot(Entry.SlotIndex)->Name;
							auto Caption = Slot.IsNone() || Slot == FName("GenericMaterial")
								? std::format("Slot {}", Entry.SlotIndex) : Slot.ToString();
							if (Context.bReadOnly)
							{
								Row.ReadOnlyLabel = MNew<MEllipsisLabel>({.Text = ""});
								Slots->AddSlot({.Content = Row.ReadOnlyLabel});
								Slots->AddSlot({.Content = MNew<MEllipsisLabel>({.Text = Caption, .Role = &FMonaStyles::Caption})});
								continue;
							}
							Row.Picker = MNew<MObjectReference>({.Required = DMaterialInterface::StaticClass(), .Initial = {FObjectKey{}},
								.Assign = [Submit, Index = Entry.SlotIndex](FReferenceValue Next) {
									const auto* Key = std::get_if<FObjectKey>(&Next);
									if (!Key) return false;
									return Submit([&](const auto& Live, const auto& Report) {
										const auto& Slot = Live.GetCurrentEntries()[Index];
										if (Key->IsNull()) return Live.ResetOverride(Report, Slot);
										return Live.AssignMaterial(Report, Slot, Cast<DMaterialInterface>(Key->ResolveObjectPtr()));
									});
								},
								.Error = Context.ReportError,
								.IsCurrent = Current, .Actions = Context.ReferenceActions,
								.Presentation = {.Caption = std::move(Caption), .ResetLabel = "Reset Override"}});
							Slots->AddSlot({.Content = Row.Picker, .Layout = {.Padding = DetailListItemPadding}});
						}
						if (!Context.bReadOnly)
						{
							Clear = Header->AddReset([Submit] {
								Submit([](const auto& Live, const auto& Report) { return Live.ClearOverrides(Report); });
							});
						}
						Host.SetContent(Box);
					}
					*Displayed = Inputs;
					for (const auto& Entry : Entries)
					{
						auto& Row = Rows[Entry.SlotIndex];
						const auto Hint = std::format("{} · {}", Entry.Label, Model.GetSourceLabel(Entry.Source));
						// Show the renderer fallback without creating a component override.
						auto* Material = Entry.Material ? Entry.Material : DMaterial::GetDefaultMaterial();
						const auto Name = Material ? Material->GetName() : "Unavailable";
						if (Row.Picker) Row.Picker->Display({FObjectKey(Material), Name, false, Entry.bHasOverride}, Hint);
						else
						{
							Row.ReadOnlyLabel->SetText(Name);
							Row.ReadOnlyLabel->SetToolTipText(Hint);
						}
					}
					if (Clear) Clear->SetCollapsed(!Model.HasStoredOverrides());
				}
			};
		};
	}

	FStaticMeshMaterialSlotDetailsModel::FStaticMeshMaterialSlotDetailsModel(DStaticMeshComponent* InComponent, bool bBuildSearchKeywords)
		: Component(InComponent)
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("LevelEditor.Details.MaterialModel");
		DStaticMesh* Mesh = Component ? Component->GetStaticMesh() : nullptr;
		bHasMesh = Mesh != nullptr;
		bHasStoredOverrides = Component && !Component->GetOverrideMaterials().empty();
		if (Mesh)
		{
			CurrentEntries.reserve(Mesh->GetMaterialSlots().size());
			uint32 Index = 0;
			for (const FMeshMaterialSlotDefinition& Slot : Mesh->GetMaterialSlots())
			{
				DMaterialInterface* Override = Component->GetMaterialOverride(Index);
				DMaterialInterface* Resolved = Component->GetMaterial(Index);
				const EStaticMeshMaterialSource Source = Override ? EStaticMeshMaterialSource::ComponentOverride
					: Slot.DefaultMaterial ? EStaticMeshMaterialSource::MeshDefault : EStaticMeshMaterialSource::EngineDefault;
				const std::string Label = std::format("[{}] {}", Index, Slot.Name);
				CurrentEntries.push_back({Index, Label,
					bBuildSearchKeywords ? std::format("Materials Material Slot {} {} {} {}", Index, Slot.Name, GetSourceLabel(Source),
						Source == EStaticMeshMaterialSource::EngineDefault ? DMaterial::DefaultMaterialPackagePath : "") : std::string{},
					Resolved, Source, Override != nullptr});
				++Index;
			}
		}
	}

	auto FStaticMeshMaterialSlotDetailsModel::GetSourceLabel(EStaticMeshMaterialSource Source) -> std::string_view
	{
		switch (Source)
		{
		case EStaticMeshMaterialSource::ComponentOverride: return "Component Override";
		case EStaticMeshMaterialSource::MeshDefault: return "Mesh Default";
		case EStaticMeshMaterialSource::EngineDefault: return "Engine Default";
		}
		return "Unknown";
	}

	auto FStaticMeshMaterialSlotDetailsModel::SubmitOverrideEdit(const std::function<void(std::string)>& Error, uint32 SlotIndex, DMaterialInterface* Material,
		EPropertyChangeType::Type ChangeType) const -> bool
	{
		FArrayProperty* Property = FindOverridesProperty(Component);
		if (!Component || !Property) return false;
		FPropertyEditTarget Target = FPropertyEditTarget::ForMember(Component, Property);
		Target.ChangeType = ChangeType;
		auto Handle = PropertyEditor::MakePropertyHandle(std::move(Target));
		if (Handle->SetValueFromCallback([SlotIndex, Material](FProperty* ScratchProperty, void* ScratchContainer, uint32 ScratchArrayIndex) {
				auto& Array = *static_cast<FArrayProperty*>(ScratchProperty);
				auto& Object = *static_cast<FObjectProperty*>(Array.GetInner());
				if (Material && Array.Num(ScratchContainer, ScratchArrayIndex) <= SlotIndex)
				{
					const auto Resized = Array.Resize(ScratchContainer, static_cast<uint64>(SlotIndex) + 1, ScratchArrayIndex);
					requiref(Resized.has_value(), "Failed to grow material overrides: {}", ToString(Resized.error()));
				}
				if (SlotIndex >= Array.Num(ScratchContainer, ScratchArrayIndex)) return;
				Object.SetObjectPropertyValue(
					Array.GetMutableElementPtr(ScratchContainer, SlotIndex, ScratchArrayIndex), Material);
				if (!Material) TrimScratchOverrides(Array, ScratchContainer, ScratchArrayIndex);
			}) == PropertyEditor::FPropertyAccess::Success) return true;
		if (Error) Error(Handle->GetLastError());
		return false;
	}

	auto FStaticMeshMaterialSlotDetailsModel::AssignMaterial(const std::function<void(std::string)>& Error, const FStaticMeshMaterialSlotDetailsEntry& Entry,
		DMaterialInterface* Material) const -> bool
	{
		if (!Material || !Component || Entry.SlotIndex >= Component->GetNumMaterials()) return false;
		return SubmitOverrideEdit(Error, Entry.SlotIndex, Material,
			Entry.bHasOverride ? EPropertyChangeType::ValueSet : EPropertyChangeType::ArrayAdd);
	}

	auto FStaticMeshMaterialSlotDetailsModel::ResetOverride(const std::function<void(std::string)>& Error, const FStaticMeshMaterialSlotDetailsEntry& Entry) const -> bool
	{
		if (!Entry.bHasOverride) return false;
		return SubmitOverrideEdit(Error, Entry.SlotIndex, nullptr, EPropertyChangeType::ArrayRemove);
	}

	auto FStaticMeshMaterialSlotDetailsModel::ClearOverrides(const std::function<void(std::string)>& Error) const -> bool
	{
		FArrayProperty* Property = FindOverridesProperty(Component);
		if (!Component || !Property || !bHasStoredOverrides) return false;
		FPropertyEditTarget Target = FPropertyEditTarget::ForMember(Component, Property);
		Target.ChangeType = EPropertyChangeType::ArrayRemove;
		auto Handle = PropertyEditor::MakePropertyHandle(std::move(Target));
		if (Handle->SetValueFromCallback([](FProperty* ScratchProperty, void* ScratchContainer, uint32 ScratchArrayIndex) {
				const auto Resized = static_cast<FArrayProperty*>(ScratchProperty)->Resize(ScratchContainer, 0, ScratchArrayIndex);
				requiref(Resized.has_value(), "Failed to clear material overrides: {}", ToString(Resized.error()));
			}) == PropertyEditor::FPropertyAccess::Success) return true;
		if (Error) Error(Handle->GetLastError());
		return false;
	}

	auto AddStaticMeshMaterialSlotDetails(IDetailLayoutBuilder& Builder, DStaticMeshComponent* Component, std::string_view Category) -> void
	{
		FStaticMeshComponentDetailsCustomization::AddRows(Builder, Component, Category);
	}

	auto CreateStaticMeshComponentDetailsCustomization() -> std::shared_ptr<IDetailCustomization>
	{
		return std::make_shared<FStaticMeshComponentDetailsCustomization>();
	}
}
