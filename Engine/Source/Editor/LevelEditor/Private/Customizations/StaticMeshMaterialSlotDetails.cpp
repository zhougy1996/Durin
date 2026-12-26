#include "StaticMeshMaterialSlotDetails.h"
#include "Profiling/Profiling.h"

#include "Asset/Asset.h"
#include "Components/StaticMeshComponent.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/Package.h"
#include "Asset/AssetPicker.h"
#include "Icons/FontAwesomeIcons.h"
#include "LevelEditorCustomizations.h"
#include "Materials/MaterialInterface.h"
#include "Misc/AssertionMacros.h"
#include "MonaImGui.h"
#include "PropertyEditor/PropertyHandle.h"
#include "PropertyEditor/MObjectReference.h"
#include "Widgets/MControls.h"
#include "StaticMesh/StaticMesh.h"

namespace Durin::LevelEditor
{
	namespace
	{
		auto GetResetTooltip(EStaticMeshMaterialSource Source) -> const char*
		{
			switch (Source)
			{
			case EStaticMeshMaterialSource::ComponentOverride:
				return "Component override. Reset to the static mesh default material.";
			case EStaticMeshMaterialSource::MeshDefault:
				return "Inherited from the static mesh default material.";
			case EStaticMeshMaterialSource::EngineDefault:
				return "No component override or mesh default is assigned; the renderer fallback is used.";
			}
			return "The material source is unknown.";
		}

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
				auto Drawer =
					[Component](FPropertyView& PropertyView, const FPropertyViewContext& ViewContext) {
						return DrawMaterials(Component, PropertyView, ViewContext);
					};
				auto& Row = Category.empty() ? Builder.AddCustomRow({}, std::move(Drawer), std::move(SearchKeywords))
					: Builder.EditCategory(Category, "Static Mesh").AddCustomRow({}, std::move(Drawer), std::move(SearchKeywords));
				Row.WholeRowContent([Weak = TWeakObjectPtr<DStaticMeshComponent>(Component)](const FDetailWidgetContext& Context) {
					return BuildMaterials(Weak, Context);
				}).MultiObjectContent("StaticMesh.Materials", *Component, BuildCommonMaterials);
			}

		private:
			// Clearing authored overrides is independent of slot ordering. Slot pickers remain
			// single-component controls until an unambiguous correspondence exists.
			static auto BuildCommonMaterials(const FDetailWidgetContext& Context) -> FDetailWidgetContent
			{
				std::vector<DObject*> Components;
				std::vector<FObjectKey> Meshes;
				for (const auto& Weak : Context.Objects)
				{
					auto* Component = Cast<DStaticMeshComponent>(Weak.Get());
					if (!Component) return {};
					Components.push_back(Component);
					Meshes.emplace_back(Component->GetStaticMesh());
				}
				auto Handle = PropertyEditor::MakePropertyHandle(Components, "OverrideMaterials");
				auto Array = Handle ? Handle->AsArray() : nullptr;
				if (!Array) return {};
				const auto Size = Array->GetSize();
				if (!Size) return {};
				auto Current = [Objects = Context.Objects, Meshes = std::move(Meshes), Array, Size,
					Revision = Array->GetRevision(), Valid = Context.IsCurrent] {
					if (!Valid() || Revision != Array->GetRevision() || Size != Array->GetSize()) return false;
					for (size_t I = 0; I < Objects.size(); ++I)
						if (Meshes[I] != FObjectKey(static_cast<DStaticMeshComponent*>(Objects[I].Get())->GetStaticMesh())) return false;
					return true;
				};
				if (!Size->Maximum) return {std::make_shared<MLabel>("No material overrides"), Current};
				auto Guarded = Context;
				Guarded.bReadOnly |= !Handle->IsEditable();
				Guarded.PrepareWrite = [Current, Prepare = Context.PrepareWrite] {
					return Current() && Prepare() && Current();
				};
				auto Content = FDetailWidgetContent::Button(Guarded, "Clear All Overrides", [Array, Error = Context.ReportError] {
					if (auto Result = Array->EmptyArray(); !Result && Error) Error(Result.error());
				});
				Content.Refresh = std::move(Current);
				return Content;
			}

			static auto BuildMaterials(TWeakObjectPtr<DStaticMeshComponent> Weak, const FDetailWidgetContext& Context)
				-> FDetailWidgetContent
			{
				using namespace PropertyEditor;
				auto* Component = Weak.Get();
				if (!Component) return {};
				const FStaticMeshMaterialSlotDetailsModel Model(Component, false);
				auto Box = std::make_shared<MVerticalBox>();
				auto Entries = Model.GetCurrentEntries();
				Box->AddChild(std::make_shared<MLabel>(std::format("Materials ({})", Entries.size())));
				if (Entries.empty())
					Box->AddChild(std::make_shared<MLabel>(Model.HasMesh() ? "The assigned static mesh has no available material slots."
						: "Assign a static mesh to edit its material slots."));

				// Slot indices alone are unsafe across a mesh swap, reimport or history replay.
				struct FSlot { FName Name; FObjectKey Material; EStaticMeshMaterialSource Source; };
				auto Slots = std::make_shared<std::vector<FSlot>>();
				auto MatchesSlots = [Weak, Slots, Mesh = FObjectKey(Component->GetStaticMesh()), Stored = Model.HasStoredOverrides()] {
					auto* Target = Weak.Get();
					if (!Target || Mesh != FObjectKey(Target->GetStaticMesh())
						|| Stored != !Target->GetOverrideMaterials().empty()) return false;
					auto* Asset = Target->GetStaticMesh();
					if (!Asset) return Slots->empty();
					const auto& Live = Asset->GetMaterialSlots();
					if (Live.size() != Slots->size()) return false;
					for (uint32 Index = 0; Index < Live.size(); ++Index)
					{
						const auto& Slot = (*Slots)[Index];
						if (Slot.Name != Live[Index].Name || Slot.Material != FObjectKey(Target->GetMaterial(Index))
							|| (Slot.Source == EStaticMeshMaterialSource::ComponentOverride) != !!Target->GetMaterialOverride(Index)) return false;
					}
					return true;
				};
				auto Current = [Valid = Context.IsCurrent, MatchesSlots] { return Valid() && MatchesSlots(); };
				auto Submit = [Weak, Current, Prepare = Context.PrepareWrite, Error = Context.ReportError](auto Edit) {
					if (!Current() || !Prepare() || !Current()) return false;
					FPropertyEditController View;
					FPropertyViewContext Policy{.ReportPropertyError = Error};
					const FStaticMeshMaterialSlotDetailsModel Live(Weak.Get(), false);
					return Edit(Live, View, Policy);
				};
				std::vector<std::shared_ptr<MObjectReference>> Pickers;
				for (const auto& Entry : Entries)
				{
					Slots->push_back({Component->GetStaticMesh()->GetMaterialSlots()[Entry.SlotIndex].Name,
						FObjectKey(Entry.Material), Entry.Source});
					auto Label = std::format("{} ({})", Entry.Label, Model.GetSourceLabel(Entry.Source));
					auto Value = AssetPicker::GetAssetPathOrNone(Entry.Material, Entry.Material ? Entry.Material->GetName() : "None");
					if (Context.bReadOnly)
					{
						Box->AddChild(std::make_shared<MLabel>(Label + "  " + Value));
						continue;
					}
					auto Picker = MObjectReference::Create(Label, DMaterialInterface::StaticClass(),
						{FObjectKey(Entry.Material), Value, false, Entry.bHasOverride},
						[Submit, Index = Entry.SlotIndex](FReferenceValue Next) {
							const auto* Key = std::get_if<FObjectKey>(&Next);
							if (!Key) return false;
							return Submit([&](const auto& Live, auto& View, const auto& Policy) {
								const auto& Slot = Live.GetCurrentEntries()[Index];
								if (Key->IsNull()) return Live.ResetOverride(View, Policy, Slot);
								return Live.AssignMaterial(View, Policy, Slot, Cast<DMaterialInterface>(Key->ResolveObjectPtr()));
							});
						}, {}, Context.ReportError, {}, Current, Context.ReferenceActions);
					Box->AddChild(Picker);
					Pickers.push_back(std::move(Picker));
				}
				if (Model.HasStoredOverrides() && !Context.bReadOnly)
				{
					auto Clear = MButton::Create("Clear All Overrides", [Submit] {
						Submit([](const auto& Live, auto& View, const auto& Policy) { return Live.ClearOverrides(View, Policy); });
					});
					Clear->SetName("ClearMaterialOverrides");
					Box->AddChild(Clear);
				}
				return {Box, [MatchesSlots, Pickers = std::move(Pickers)] {
					if (!MatchesSlots()) return false;
					for (const auto& Picker : Pickers) Picker->Refresh();
					return true;
				}};
			}

			static auto DrawMaterials(DStaticMeshComponent* Component, FPropertyView& PropertyView,
				const FPropertyViewContext& Context) -> bool
			{
				DURIN_PROFILE_CPU_ZONE_NAMED("LevelEditor.Details.Materials");
				const auto* Mesh = Component->GetStaticMesh();
				const uint64 SlotCount = Mesh ? Mesh->GetMaterialSlots().size() : 0;
				ImGui::PushID("StaticMeshMaterials");
				if (!MonaImGui::PropertyEdit::BeginFixedArray(
					"##Materials", "Materials", SlotCount))
				{
					ImGui::PopID();
					return false;
				}

				const FStaticMeshMaterialSlotDetailsModel Model(Component, false);
				bool bChanged = false;
				if (Model.GetCurrentEntries().empty())
				{
					MonaImGui::PropertyEdit::BeginRow("Material Slots", true);
					ImGui::TextDisabled(Model.HasMesh()
						? "The assigned static mesh has no available material slots."
						: "Assign a static mesh to edit its material slots.");
					MonaImGui::PropertyEdit::EndRow(true);
				}
				for (const FStaticMeshMaterialSlotDetailsEntry& Entry : Model.GetCurrentEntries())
					bChanged |= DrawCurrentRow(Model, Entry, PropertyView, Context);
				if (Model.HasStoredOverrides())
				{
					MonaImGui::PropertyEdit::BeginRow("Actions", Context.bReadOnly);
					if (!Context.bReadOnly && ImGui::SmallButton("Clear All Overrides"))
					{
						bChanged |= Model.ClearOverrides(PropertyView, Context);
					}
					MonaImGui::PropertyEdit::EndRow(Context.bReadOnly);
				}

				MonaImGui::PropertyEdit::EndFixedArray();
				ImGui::PopID();
				return bChanged;
			}

			static auto DrawCurrentRow(const FStaticMeshMaterialSlotDetailsModel& Model, const FStaticMeshMaterialSlotDetailsEntry& Entry,
				FPropertyView& PropertyView, const FPropertyViewContext& Context) -> bool
			{
				bool bChanged = false;
				FTopLevelAssetPath MaterialPath;
				const bool bHasMaterialAsset = Entry.Material && Entry.Material->GetPackage()
					&& FTopLevelAssetPath::TryCreate(Entry.Material->GetObjectPath(), MaterialPath)
					&& FindAssetExact(MaterialPath);
				const std::array<FAssetPickerAction, 2> AssetActions{{
					{
						.Icon = Icons::Crosshairs,
						.ButtonId = "RevealMaterial",
						.Tooltip = "Reveal the resolved material in the Content Browser.",
						.bEnabled = bHasMaterialAsset && static_cast<bool>(Context.RevealAsset),
						.Execute = [&Context, &MaterialPath](std::string& Error) {
							return Context.RevealAsset && Context.RevealAsset(MaterialPath, Error);
						},
					},
					{
						.Icon = Icons::RotateLeft,
						.ButtonId = "ResetOverride",
						.Tooltip = GetResetTooltip(Entry.Source),
						.bEnabled = Entry.bHasOverride,
						.Execute = [&](std::string& Error) {
							auto EditContext = Context;
							EditContext.ReportPropertyError = [&](std::string Message) { Error = std::move(Message); };
							bChanged = Model.ResetOverride(PropertyView, EditContext, Entry);
							return bChanged;
						},
					},
				}};
				ImGui::PushID(static_cast<int>(Entry.SlotIndex));
				MonaImGui::PropertyEdit::BeginRow(Entry.Label.c_str(), Context.bReadOnly);
				const FAssetPickerResult Result = AssetPicker::Draw({
					.ComboId = "##Material", .SearchId = "##MaterialSearch", .SearchHint = "Search materials...",
					.RequiredClass = DMaterialInterface::StaticClass(), .ClassPolicy = EAssetClassPolicy::Derived,
					.CurrentSelection = Entry.Material, .SearchText = AssetSearchText, .bAllowNone = false,
					.AssignSelection = [&](DObject* Selection, std::string& Error) {
						if (Context.bReadOnly) { Error = "Details are read-only."; return false; }
						auto* Material = Cast<DMaterialInterface>(Selection);
						if (!Material) { Error = "Static-mesh slots accept material assets only."; return false; }
						auto EditContext = Context;
						EditContext.ReportPropertyError = [&](std::string Message) { Error = std::move(Message); };
						bChanged = Model.AssignMaterial(PropertyView, EditContext, Entry, Material);
						return bChanged;
					},
					.AdditionalTrailingActions = AssetActions,
				});
				MonaImGui::PropertyEdit::EndRow(Context.bReadOnly);
				if (!Result.Error.empty()) PropertyView.ReportEditError(Context, Result.Error);
				ImGui::PopID();
				return bChanged;
			}

			inline static std::array<char, 256> AssetSearchText{};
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
					bBuildSearchKeywords ? std::format("Materials Material Slot {} {} {}", Index, Slot.Name, GetSourceLabel(Source)) : std::string{},
					Resolved, Source, Override != nullptr});
				++Index;
			}
		}
	}

	auto FStaticMeshMaterialSlotDetailsModel::IsSupportedMaterialClass(const DClass* CandidateClass) -> bool
	{
		return AssetPicker::MatchesClass(CandidateClass, DMaterialInterface::StaticClass(), EAssetClassPolicy::Derived);
	}

	auto FStaticMeshMaterialSlotDetailsModel::GetSourceLabel(EStaticMeshMaterialSource Source) -> std::string_view
	{
		switch (Source)
		{
		case EStaticMeshMaterialSource::ComponentOverride: return "Component Override";
		case EStaticMeshMaterialSource::MeshDefault: return "Mesh Default";
		case EStaticMeshMaterialSource::EngineDefault: return "Engine Default (/Engine/Materials/DefaultMaterial)";
		}
		return "Unknown";
	}

	auto FStaticMeshMaterialSlotDetailsModel::SubmitOverrideEdit(FPropertyEditController& PropertyView,
		const FPropertyViewContext& Context, uint32 SlotIndex, DMaterialInterface* Material,
		EPropertyChangeType::Type ChangeType, bool bContinuous) const -> bool
	{
		FArrayProperty* Property = FindOverridesProperty(Component);
		if (!Component || !Property) return false;
		FPropertyEditTarget Target = FPropertyEditTarget::ForMember(Component, Property);
		Target.LogicalIdentity.resize(sizeof(SlotIndex));
		std::memcpy(Target.LogicalIdentity.data(), &SlotIndex, sizeof(SlotIndex));
		Target.ChangeType = ChangeType;
		return PropertyView.SubmitPropertyValueEdit(Context, Target,
			[SlotIndex, Material](FProperty* ScratchProperty, void* ScratchContainer, uint32 ScratchArrayIndex) {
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
			}, bContinuous);
	}

	auto FStaticMeshMaterialSlotDetailsModel::AssignMaterial(FPropertyEditController& PropertyView,
		const FPropertyViewContext& Context, const FStaticMeshMaterialSlotDetailsEntry& Entry,
		DMaterialInterface* Material, bool bContinuous) const -> bool
	{
		if (!Material || !Component || Entry.SlotIndex >= Component->GetNumMaterials()) return false;
		return SubmitOverrideEdit(PropertyView, Context, Entry.SlotIndex, Material,
			Entry.bHasOverride ? EPropertyChangeType::ValueSet : EPropertyChangeType::ArrayAdd, bContinuous);
	}

	auto FStaticMeshMaterialSlotDetailsModel::ResetOverride(FPropertyEditController& PropertyView,
		const FPropertyViewContext& Context, const FStaticMeshMaterialSlotDetailsEntry& Entry) const -> bool
	{
		if (!Entry.bHasOverride) return false;
		return SubmitOverrideEdit(PropertyView, Context, Entry.SlotIndex, nullptr, EPropertyChangeType::ArrayRemove);
	}

	auto FStaticMeshMaterialSlotDetailsModel::ClearOverrides(FPropertyEditController& PropertyView,
		const FPropertyViewContext& Context) const -> bool
	{
		FArrayProperty* Property = FindOverridesProperty(Component);
		if (!Component || !Property || !bHasStoredOverrides) return false;
		FPropertyEditTarget Target = FPropertyEditTarget::ForMember(Component, Property);
		Target.ChangeType = EPropertyChangeType::ArrayRemove;
		return PropertyView.SubmitPropertyValueEdit(Context, Target,
			[](FProperty* ScratchProperty, void* ScratchContainer, uint32 ScratchArrayIndex) {
				const auto Resized = static_cast<FArrayProperty*>(ScratchProperty)->Resize(ScratchContainer, 0, ScratchArrayIndex);
				requiref(Resized.has_value(), "Failed to clear material overrides: {}", ToString(Resized.error()));
			}, false);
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
