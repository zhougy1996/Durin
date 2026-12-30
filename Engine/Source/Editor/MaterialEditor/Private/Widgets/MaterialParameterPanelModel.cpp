#include "Widgets/MaterialParameterPanelModel.h"

#include "DObject/DurinPropertyTypes.h"
#include "DObject/Class.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Misc/AssertionMacros.h"

namespace Durin::MaterialEditor
{
	namespace
	{
		auto FindArrayProperty(DObject* Object, FName Name) -> FArrayProperty*
		{
			FProperty* Property = Object ? Object->GetClass()->FindPropertyByName(Name) : nullptr;
			return Property && Property->GetKind() == DurinCodeGen::EPropertyGenFlags::Array
				? static_cast<FArrayProperty*>(Property) : nullptr;
		}

		auto CanonicalizeValue(
			const FMaterialParameterDefinition& Definition,
			const FMaterialParameterValue& Value
		)
			-> FMaterialParameterValue
		{
			if (Definition.Type != EMaterialParameterType::Scalar
				|| Definition.Presentation != EMaterialParameterPresentation::Integer) return Value;
			float Scalar = Value.GetScalar();
			if (!std::isfinite(Scalar)) Scalar = Definition.Value.GetScalar();
			if (Definition.bHasRange)
				Scalar = std::clamp(Scalar, Definition.MinimumValue, Definition.MaximumValue);
			return FMaterialParameterValue::MakeScalar(std::floor(Scalar + 0.5f));
		}

		auto SubmitRootArrayEdit(
			const std::function<void(std::string)>& Error,
			DObject* Object,
			FArrayProperty* Property,
			EPropertyChangeType::Type ChangeType,
			const std::function<void(const FArrayProperty&, void*, uint32)>& Mutate
		) -> bool
		{
			if (!Object || !Property || !Mutate) return false;
			FPropertyEditTarget Target = FPropertyEditTarget::ForMember(Object, Property);
			Target.ChangeType = ChangeType;
			const auto Assign = [Mutate](FProperty* ScratchProperty, void* ScratchContainer, uint32 ScratchArrayIndex) {
					Mutate(*static_cast<FArrayProperty*>(ScratchProperty), ScratchContainer, ScratchArrayIndex);
				};
			auto Handle = PropertyEditor::MakePropertyHandle(std::move(Target));
			if (Handle->SetValueFromCallback(Assign) == PropertyEditor::FPropertyAccess::Success) return true;
			if (Error) Error(Handle->GetLastError());
			return false;
		}

		template<typename TRecord>
		auto RemoveScratchOverride(
			const FArrayProperty& Property,
			void* Container,
			uint32 ArrayIndex,
			const FGuid& ParameterId, const FMaterialParameterInfo& Info
		) -> void
		{
			const uint64 Count = Property.Num(Container, ArrayIndex);
			for (uint64 Index = 0; Index < Count; ++Index)
			{
				auto* Entry = static_cast<TRecord*>(
					Property.GetMutableElementPtr(Container, Index, ArrayIndex));
				if (!Entry || (Info.IsGlobal() ? Entry->ParameterInfo != Info : (Entry->ParameterInfo.IsGlobal() || Entry->ParameterId != ParameterId))) continue;
				for (uint64 MoveIndex = Index + 1; MoveIndex < Count; ++MoveIndex)
				{
					auto* Destination = static_cast<TRecord*>(
						Property.GetMutableElementPtr(Container, MoveIndex - 1, ArrayIndex));
					auto* Source = static_cast<TRecord*>(
						Property.GetMutableElementPtr(Container, MoveIndex, ArrayIndex));
					*Destination = std::move(*Source);
				}
				const auto Resized = Property.Resize(Container, Count - 1, ArrayIndex);
				requiref(Resized.has_value(), "Failed to remove material parameter override: {}", ToString(Resized.error()));
				return;
			}
		}
	}

	FMaterialParameterPanelModel::FMaterialParameterPanelModel(DMaterialInterface* InMaterial, std::function<void()> OnInvalidated)
		: Material(InMaterial)
		, Instance(Cast<DMaterialInstance>(InMaterial))
	{
		ObservedMaterial = InMaterial;
		if (InMaterial)
			ChangeHandle = InMaterial->GetParameterChanges().AddLambda(
				[State = std::weak_ptr<bool>(Invalidated), Notify = std::move(OnInvalidated)] {
					const auto Dirty = State.lock();
					if (!Dirty || *Dirty) return;
					*Dirty = true;
					if (Notify) Notify();
				});
		Refresh();
	}

	FMaterialParameterPanelModel::~FMaterialParameterPanelModel()
	{
		if (auto* Owner = ObservedMaterial.Get()) Owner->GetParameterChanges().Remove(ChangeHandle);
	}

	auto FMaterialParameterPanelModel::Refresh() -> void
	{
		if (!std::exchange(*Invalidated, false)) return;
		Material = ObservedMaterial.Get();
		Instance = Cast<DMaterialInstance>(Material);
		Entries.clear();
		if (!Material) return;
		const auto Reachability = Instance ? Instance->GetAuthoredParameterReachability() : nullptr;
		for (const auto& Item : Material->GetParameterDefinitions())
		{
			if (Instance && !Reachability->Parameters.contains(Item.GetKey())) continue;
			const auto* Definition = &Item;
			FResolvedMaterialParameter Resolved;
			if (!Material->ResolveParameterValueByInfo(Definition->Type, Definition->GetParameterInfo(), Resolved)) continue;
			std::string DeclarationPath;
			if (Reachability)
				if (const auto Found = Reachability->DeclarationPaths.find(Definition->Id); Found != Reachability->DeclarationPaths.end())
					DeclarationPath = Found->second;
			Entries.push_back({
				.Definition = *Definition,
				.ParameterId = Definition->Id,
				.ParameterInfo = Definition->GetParameterInfo(),
				.Value = Resolved.Value,
				.Source = Resolved.Source,
				.DeclarationPath = std::move(DeclarationPath),
				.Control = SelectControl(*Definition),
				.bCanOverride = Instance != nullptr,
				.bHasLocalOverride = Resolved.bHasLocalOverride,
			});
		}
		std::ranges::stable_sort(Entries, {}, [](const auto& Entry) { return Entry.Definition->SortOrder; });
		if (!Instance) return;
		Instance->VisitLocalParameterOverrides([&](const FMaterialParameterInfo& Info, const FGuid& Id, const FMaterialParameterValue& Value) {
			const auto* Definition = Material->FindParameterDefinitionByInfo(Value.GetType(), Info);
			if (Definition && Definition->Value.HasSameType(Value) && Reachability->Parameters.contains(Definition->GetKey())) return;
			Entries.push_back({.ParameterId = Id, .ParameterInfo = Info, .Value = Value, .bCanOverride = true,
				.bHasLocalOverride = true, .bOrphan = true});
		});
	}

	auto FMaterialParameterPanelModel::SelectControl(const FMaterialParameterDefinition& Definition)
		-> EMaterialParameterControlKind
	{
		switch (Definition.Presentation)
		{
		case EMaterialParameterPresentation::Drag:
			if (Definition.Type == EMaterialParameterType::Scalar)
				return Definition.bHasRange ? EMaterialParameterControlKind::RangedScalar : EMaterialParameterControlKind::Scalar;
			return (Definition.Type == EMaterialParameterType::Vector4)
				? EMaterialParameterControlKind::Vector : EMaterialParameterControlKind::Unsupported;
		case EMaterialParameterPresentation::Integer:
			return Definition.Type == EMaterialParameterType::Scalar
				? EMaterialParameterControlKind::IntegerScalar : EMaterialParameterControlKind::Unsupported;
		case EMaterialParameterPresentation::Color:
			return Definition.Type == EMaterialParameterType::Vector4
				? EMaterialParameterControlKind::Color : EMaterialParameterControlKind::Unsupported;
		case EMaterialParameterPresentation::AssetPicker:
			return Definition.Type == EMaterialParameterType::Texture
				? EMaterialParameterControlKind::AssetPicker : EMaterialParameterControlKind::Unsupported;
		case EMaterialParameterPresentation::Default:
			switch (Definition.Type)
			{
			case EMaterialParameterType::Scalar:
				return Definition.bHasRange ? EMaterialParameterControlKind::RangedScalar
					: EMaterialParameterControlKind::Scalar;
			case EMaterialParameterType::Vector4: return EMaterialParameterControlKind::Vector;
			case EMaterialParameterType::Texture: return EMaterialParameterControlKind::AssetPicker;
			case EMaterialParameterType::Vector:
			case EMaterialParameterType::Vector2: return EMaterialParameterControlKind::Unsupported;
			}
		}
		return EMaterialParameterControlKind::Unsupported;
	}

	auto FMaterialParameterPanelModel::SubmitValueEdit(
		const std::function<void(std::string)>& Error,
		const FMaterialParameterPanelEntry& Entry,
		const FMaterialParameterValue& Value
	) const -> bool
	{
		if (!Entry.Definition || Entry.bOrphan || !Material || !Instance || !Entry.bHasLocalOverride) return false;
		if (Entry.Definition->Type != Value.GetType()
			|| (Value.GetType() == EMaterialParameterType::Texture && !Value.GetTexture().IsValid())) return false;
		return VisitMaterialParameterValueType(Entry.Definition->Type, [&]<typename TRecord>() {
			FArrayProperty* Property = FindArrayProperty(Instance, TRecord::PropertyName());
			if (!Property || !Property->GetInner() || Property->GetInner()->GetKind() != DurinCodeGen::EPropertyGenFlags::Struct) return false;
			const auto* Record = static_cast<const FStructProperty*>(Property->GetInner());
			if (Record->GetStruct() != TRecord::StaticStruct()) return false;
			const auto* Field = Record->GetStruct()->FindPropertyByName("Value");
			if (!Field) return false;
			const uint64 Count = Property->Num(Instance, 0);
			for (uint64 Index = 0; Index < Count; ++Index)
			{
				const auto* Row = static_cast<const TRecord*>(Property->GetMutableElementPtr(Instance, Index, 0));
				if (!Row || Row->ParameterInfo != Entry.ParameterInfo || Row->ParameterId != Entry.ParameterId) continue;
				auto Target = FPropertyEditTarget::ForMember(Instance, Property).ForArrayElement(Record, Index).ForStructMember(Field);
				Target.BindArrayRow(&TRecord::ParameterInfo, Row->ParameterInfo, &TRecord::ParameterId, Row->ParameterId);
				TRecord Proposed;
				Proposed.SetValue(CanonicalizeValue(*Entry.Definition, Value));
				auto Handle = PropertyEditor::MakePropertyHandle(std::move(Target));
				if (Handle->SetValueFromCallback([Edited = Proposed.Value](FProperty*, void* Container, uint32) {
					static_cast<TRecord*>(Container)->Value = Edited;
				}) == PropertyEditor::FPropertyAccess::Success) return true;
				if (Error) Error(Handle->GetLastError());
				return false;
			}
			return false;
		});
	}

	auto FMaterialParameterPanelModel::SetOverrideEnabled(
		const std::function<void(std::string)>& Error,
		const FMaterialParameterPanelEntry& Entry,
		bool bEnabled
	) const -> bool
	{
		if (!Instance || !Entry.Definition || Entry.bOrphan || Entry.bHasLocalOverride == bEnabled) return false;
		return VisitMaterialParameterValueType(Entry.Definition->Type, [&]<typename TRecord>() {
			FArrayProperty* Property = FindArrayProperty(Instance, TRecord::PropertyName());
			return SubmitRootArrayEdit(Error, Instance, Property,
				bEnabled ? EPropertyChangeType::ArrayAdd : EPropertyChangeType::ArrayRemove,
				[Id = Entry.ParameterId, Info = Entry.Definition->GetParameterInfo(), Value = CanonicalizeValue(*Entry.Definition, Entry.Value), bEnabled](
					const FArrayProperty& ScratchProperty, void* ScratchContainer, uint32 ScratchArrayIndex) {
					if (bEnabled)
					{
						const uint64 Count = ScratchProperty.Num(ScratchContainer, ScratchArrayIndex);
						const auto Resized = ScratchProperty.Resize(ScratchContainer, Count + 1, ScratchArrayIndex);
						requiref(Resized.has_value(), "Failed to add material parameter override: {}", ToString(Resized.error()));
						auto* Override = static_cast<TRecord*>(
							ScratchProperty.GetMutableElementPtr(ScratchContainer, Count, ScratchArrayIndex));
						Override->ParameterId = Id;
						Override->ParameterInfo = Info;
						Override->SetValue(Value);
					}
					else RemoveScratchOverride<TRecord>(ScratchProperty, ScratchContainer, ScratchArrayIndex, Id, Info);
				});
		});
	}

	auto FMaterialParameterPanelModel::RemoveOrphan(
		const std::function<void(std::string)>& Error,
		const FMaterialParameterPanelEntry& Entry
	) const -> bool
	{
		if (!Instance || !Entry.bOrphan) return false;
		if (Entry.ParameterInfo.IsGlobal() && !Instance->IsParameterValueOrphanByInfo(Entry.Value.GetType(), Entry.ParameterInfo)) return false;
		return VisitMaterialParameterValueType(Entry.Value.GetType(), [&]<typename TRecord>() {
			FArrayProperty* Property = FindArrayProperty(Instance, TRecord::PropertyName());
			return SubmitRootArrayEdit(Error, Instance, Property,
				EPropertyChangeType::ArrayRemove,
				[Id = Entry.ParameterId, Info = Entry.ParameterInfo](const FArrayProperty& ScratchProperty,
					void* ScratchContainer, uint32 ScratchArrayIndex) {
					RemoveScratchOverride<TRecord>(ScratchProperty, ScratchContainer, ScratchArrayIndex, Id, Info);
				});
		});
	}
}
