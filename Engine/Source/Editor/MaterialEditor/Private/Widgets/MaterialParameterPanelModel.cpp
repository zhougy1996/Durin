#include "Widgets/MaterialParameterPanelModel.h"

#include "DObject/DurinPropertyTypes.h"
#include "DObject/Class.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstanceParameters.h"
#include "Materials/MaterialInstance.h"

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
			const FMaterialParameterMetadata& Definition,
			const FMaterialParameterValue& Value
		)
			-> FMaterialParameterValue
		{
			if (Definition.GetType() != EMaterialParameterType::Scalar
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
	}

	FMaterialParameterPanelModel::FMaterialParameterPanelModel(DMaterialInterface* InMaterial)
		: ObservedMaterial(InMaterial)
	{
		Refresh();
	}

	auto FMaterialParameterPanelModel::Refresh() -> void
	{
		Material = ObservedMaterial.Get();
		Instance = Cast<DMaterialInstance>(Material);
		Entries.clear();
		if (!Material) return;
		for (const auto& Definition : Material->GetParameterDefinitions())
		{
			if (!IsDynamicMaterialParameterType(Definition.GetType())) continue;
			FMaterialParameterMetadata Resolved;
			if (!Material->ResolveParameterValueByInfo(Definition.GetType(), Definition.GetParameterInfo(), Resolved)) continue;
			Entries.push_back({
				.Definition = Definition,
				.Value = Resolved.Value,
				.Source = Resolved.Source,
				.Control = SelectControl(Definition),
				.bCanOverride = Instance != nullptr,
				.bHasLocalOverride = Resolved.bHasLocalOverride,
			});
		}
		std::ranges::stable_sort(Entries, {}, [](const auto& Entry) { return Entry.Definition.SortOrder; });
	}

	auto FMaterialParameterPanelModel::SelectControl(const FMaterialParameterMetadata& Definition)
		-> EMaterialParameterControlKind
	{
		switch (Definition.Presentation)
		{
		case EMaterialParameterPresentation::Drag:
			if (Definition.GetType() == EMaterialParameterType::Scalar)
				return Definition.bHasRange ? EMaterialParameterControlKind::RangedScalar : EMaterialParameterControlKind::Scalar;
			return (Definition.GetType() == EMaterialParameterType::Vector4)
				? EMaterialParameterControlKind::Vector : EMaterialParameterControlKind::Unsupported;
		case EMaterialParameterPresentation::Integer:
			return Definition.GetType() == EMaterialParameterType::Scalar
				? EMaterialParameterControlKind::IntegerScalar : EMaterialParameterControlKind::Unsupported;
		case EMaterialParameterPresentation::Color:
			return Definition.GetType() == EMaterialParameterType::Vector4
				? EMaterialParameterControlKind::Color : EMaterialParameterControlKind::Unsupported;
		case EMaterialParameterPresentation::AssetPicker:
			return Definition.GetType() == EMaterialParameterType::Texture
				? EMaterialParameterControlKind::AssetPicker : EMaterialParameterControlKind::Unsupported;
		case EMaterialParameterPresentation::Default:
			switch (Definition.GetType())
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
		if (!Material || !Instance || !Entry.bHasLocalOverride) return false;
		if (Entry.Definition.GetType() != Value.GetType()
			|| (Value.GetType() == EMaterialParameterType::Texture && !Value.GetTexture().IsValid())) return false;
		return VisitMaterialParameterValueType(Entry.Definition.GetType(), [&]<typename TRecord>() {
			FArrayProperty* Property = FindArrayProperty(Instance, TRecord::PropertyName());
			if (!Property || !Property->GetInner() || Property->GetInner()->GetKind() != DurinCodeGen::EPropertyGenFlags::Struct) return false;
			const auto* Record = static_cast<const FStructProperty*>(Property->GetInner());
			if (Record->GetStruct() != TRecord::StaticStruct()) return false;
			const auto* Field = Record->GetStruct()->FindPropertyByName("Value");
			if (!Field) return false;
			const FConstScriptArrayHelper View(*Property, Property->GetValuePtr(Instance));
			const uint64 Count = View.Num();
			for (uint64 Index = 0; Index < Count; ++Index)
			{
				const auto* Row = static_cast<const TRecord*>(View.GetElement(Index));
				if (!Row || Row->ParameterInfo != Entry.Definition.GetParameterInfo() || Row->ParameterId != Entry.Definition.Id) continue;
				auto Target = FPropertyEditTarget::ForMember(Instance, Property).ForArrayElement(Record, Index).ForStructMember(Field);
				Target.BindArrayRow(&TRecord::ParameterInfo, Row->ParameterInfo, &TRecord::ParameterId, Row->ParameterId);
				TRecord Proposed;
				Proposed.SetValue(CanonicalizeValue(Entry.Definition, Value));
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
		if (!Instance || Entry.bHasLocalOverride == bEnabled) return false;
		return VisitMaterialParameterValueType(Entry.Definition.GetType(), [&]<typename TRecord>() {
			FArrayProperty* Property = FindArrayProperty(Instance, TRecord::PropertyName());
			return SubmitRootArrayEdit(Error, Instance, Property,
				bEnabled ? EPropertyChangeType::ArrayAdd : EPropertyChangeType::ArrayRemove,
				[Owner = Instance, Id = Entry.Definition.Id, Info = Entry.Definition.GetParameterInfo(), Value = CanonicalizeValue(Entry.Definition, Entry.Value), bEnabled](
					const FArrayProperty& ScratchProperty, void* ScratchContainer, uint32 ScratchArrayIndex) {
					auto& Records = *ScratchProperty.ContainerPtrToValuePtr<std::vector<TRecord>>(ScratchContainer, ScratchArrayIndex);
					const auto Definitions = Owner->GetParameterDefinitions();
					std::erase_if(Records, [&](const TRecord& Record) {
						if (Record.ParameterInfo == Info) return true;
						const FMaterialParameterKey Key{TRecord::Type, Record.ParameterInfo.Name};
						const auto It = std::ranges::find(Definitions, Key, &FMaterialParameterMetadata::GetKey);
						return It == Definitions.end() || !It->Value.HasSameType(Record.GetValue());
					});
					if (bEnabled)
					{
						auto& Override = Records.emplace_back();
						Override.ParameterId = Id;
						Override.ParameterInfo = Info;
						Override.SetValue(Value);
					}
				});
		});
	}
}
