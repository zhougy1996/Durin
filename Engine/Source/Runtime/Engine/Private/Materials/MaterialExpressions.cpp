#include "Materials/MaterialExpressionSnapshot.h"
#include "Materials/MaterialGraphChanges.h"
#include "DObject/Class.h"
#include "DObject/DurinPropertyTypes.h"
#include "DObject/PropertyChange.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionNumeric.h"
#include "Materials/MaterialExpressionTextureSample.h"
#include "Materials/MaterialExpressionConstant.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialExpressionInputs.h"
#include "Materials/MaterialExpressionMaterialAttributes.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionParameter.h"
#include "Materials/MaterialExpressionScalarParameter.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionVector4Parameter.h"
#include "Materials/MaterialCustomVersion.h"
#include "Serialization/Archive.h"

#include "Threading/RunnableThread.h"
#include "Materials/MaterialFunctionInterface.h"
#include "Materials/MaterialFunction.h"
#include "Materials/Material.h"
#include "DObject/Property.h"
#include "DObject/Archive.h"

namespace Durin
{
#if DURIN_WITH_EDITOR
	auto DMaterialExpressionNumeric::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		return GetNumericInputInfo(Index, {});
	}

	auto DMaterialExpressionNumeric::GetNumericInputInfo(int32 Index, std::initializer_list<std::string_view> Names,
		MaterialPins::FTypes Types, bool bAllowImplicitCast) const -> FMaterialExpressionInputInfo
	{
		if (Index < 0 || static_cast<uint32>(Index) >= GetAuthoredInputCount()) return {};
		const auto Name = static_cast<size_t>(Index) < Names.size() ? Names.begin()[Index] : std::string_view{"Value"};
		FMaterialExpressionInputInfo Input{.Name = Name, .bAllowImplicitCast = bAllowImplicitCast, .AcceptedTypes = Types};
		if (std::has_single_bit(Types)) Input.Type = EMaterialProgramValueType(std::countr_zero(Types));
		return Input;
	}

	namespace
	{
		auto DescribeTextureSampleInput(FMaterialExpressionTextureSample Sample, int32 Index, EMaterialTextureReadMode Mode)
			-> FMaterialExpressionInputInfo
		{

			using Type = EMaterialProgramValueType;
			if (Index < 0) return {};
			const bool bCube = Sample.Dimension == EMaterialTextureDimension::TextureCube;
			const bool bParameter = Sample.bParameter;
			const auto CoordinateType = bCube ? Type::Float3 : Type::Float2;
			if (!bParameter && Index == 0) return {"Texture", bCube ? Type::TextureCube : Type::Texture2D};
			switch (Index - (bParameter ? 0 : 1))
			{
			case 0: return {bCube ? "Direction" : "UV", CoordinateType};
			case 1: return {"Mip Value", Type::Float, Mode == EMaterialTextureReadMode::Level || Mode == EMaterialTextureReadMode::Bias};
			case 2: return {"DDX", CoordinateType, Mode == EMaterialTextureReadMode::Grad};
			case 3: return {"DDY", CoordinateType, Mode == EMaterialTextureReadMode::Grad};
			default: return {};
			}
		}

	}

	auto DMaterialExpressionTextureSample2D::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		return DescribeTextureSampleInput(Sample, Index, ReadMode);
	}

	auto DMaterialExpressionTextureSampleCube::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		return DescribeTextureSampleInput(Sample, Index, ReadMode);
	}

	auto DMaterialExpressionTextureSampleParameter2D::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		return DescribeTextureSampleInput(Sample, Index, ReadMode);
	}

	auto DMaterialExpressionTextureSampleParameterCube::GetInputInfo(int32 Index) const -> FMaterialExpressionInputInfo
	{
		return DescribeTextureSampleInput(Sample, Index, ReadMode);
	}

	auto FMaterialExpressionInputInfo::GetCatalogName() const -> std::string_view
	{
		if (!CatalogAlias.empty()) return CatalogAlias;
		return Name.empty() ? "Value" : Name;
	}

	auto FMaterialExpressionInputInfo::AcceptsType(EMaterialProgramValueType Source) const -> bool
	{
		const auto Declared = MaterialPins::FTypes(AcceptedTypes | (Type ? MaterialPins::Type(*Type) : 0));
		if (Declared & MaterialPins::Type(Source)) return true;
		if (!bAllowImplicitCast || !std::has_single_bit(Declared)) return false;
		return CanValidCast(Source, EMaterialProgramValueType(std::countr_zero(Declared)));
	}

	auto FMaterialExpressionInputInfo::GetAcceptedValueTypes() const -> std::vector<EMaterialProgramValueType>
	{
		std::vector<EMaterialProgramValueType> Types;
		auto Preferred = Type;
		if (!Preferred && std::has_single_bit(AcceptedTypes))
			Preferred = EMaterialProgramValueType(std::countr_zero(AcceptedTypes));
		if (Preferred) Types.push_back(*Preferred);
		for (uint8 Value = 0; Value <= uint8(EMaterialProgramValueType::StaticBool); ++Value)
		{
			const auto Source = EMaterialProgramValueType(Value);
			if (Source != Preferred && AcceptsType(Source)) Types.push_back(Source);
		}
		return Types;
	}

	auto DMaterialExpression::IsAllowedIn(const DObject* MaterialOrFunction) const -> bool
	{
		return Cast<DMaterial>(MaterialOrFunction) || Cast<DMaterialFunction>(MaterialOrFunction);
	}

	auto DMaterialExpressionParameter::IsAllowedIn(const DObject* MaterialOrFunction) const -> bool
	{
		return Cast<DMaterial>(MaterialOrFunction) != nullptr;
	}

	auto DMaterialExpressionFunctionInput::IsAllowedIn(const DObject* MaterialOrFunction) const -> bool
	{
		return Cast<DMaterialFunction>(MaterialOrFunction) != nullptr;
	}

	auto DMaterialExpressionFunctionOutput::IsAllowedIn(const DObject* MaterialOrFunction) const -> bool
	{
		return Cast<DMaterialFunction>(MaterialOrFunction) != nullptr;
	}

	auto DMaterialExpression::PostInitProperties() -> void
	{
		Super::PostInitProperties();
		GetClass()->ForEachProperty([&](FProperty* Property) {
			if (Property->HasAnyPropertyFlags(EPropertyFlags::Deprecated) || Property->GetKind() != DurinCodeGen::EPropertyGenFlags::Struct) return;
			const auto* Struct = static_cast<FStructProperty*>(Property)->GetStruct();
			if (Struct == FMaterialNumericInput::StaticStruct())
			{
				for (uint32 Element = 0; Element < Property->GetArrayDim(); ++Element)
				{
					auto* Numeric = static_cast<FMaterialNumericInput*>(Property->GetValuePtr(this, Element));
					FixedInputs.push_back({&Numeric->Connection, Numeric});
				}
				return;
			}
			if (Struct != FMaterialExpressionInput::StaticStruct()) return;
			for (uint32 Element = 0; Element < Property->GetArrayDim(); ++Element)
				FixedInputs.push_back({static_cast<FMaterialExpressionInput*>(Property->GetValuePtr(this, Element)), nullptr});
		});
	}

	auto DMaterialExpression::GetNumericInputDefault(int32 Index) const -> std::optional<FMaterialNumericInputView>
	{
		if (Index < 0 || static_cast<size_t>(Index) >= FixedInputs.size()) return {};
		if (const auto* Scalar = GetScalarInputDefault(Index))
			return FMaterialNumericInputView(*FixedInputs[Index].Connection, true, std::span(Scalar, 1));
		const auto* Numeric = FixedInputs[Index].Numeric;
		if (!Numeric) return {};
		return FMaterialNumericInputView(*Numeric);
	}

	auto DMaterialExpression::FindNumericInput(const FMaterialExpressionInput& Input) const -> const FMaterialNumericInput*
	{
		const auto Slot = std::ranges::find(FixedInputs, &Input, &FFixedInput::Connection);
		return Slot == FixedInputs.end() ? nullptr : Slot->Numeric;
	}

	auto DMaterialExpression::VisitStoredInputs(const FStoredInputVisitor& Visit) -> void
	{
		for (uint32 Index = 0; Index < FixedInputs.size(); ++Index)
			Visit(Index, *FixedInputs[Index].Connection);
	}

	auto DMaterialExpression::GetInput(int32 Index) -> FMaterialExpressionInput*
	{
		return Index >= 0 && static_cast<size_t>(Index) < FixedInputs.size() ? FixedInputs[Index].Connection : nullptr;
	}

	auto DMaterialExpressionMakeMaterialAttributes::GetInput(int32 Index) -> FMaterialExpressionInput*
	{
		return std::in_range<uint8>(Index) ? GetExpressionInputForProperty(static_cast<EMaterialProperty>(Index)) : nullptr;
	}

	auto DMaterialExpressionSetMaterialAttributes::GetInput(int32 Index) -> FMaterialExpressionInput*
	{
		if (Index == 0) return &Surface;
		if (Index < 1 || !std::in_range<uint8>(Index - 1)) return nullptr;
		const auto Property = static_cast<EMaterialProperty>(Index - 1);
		for (auto& Attribute : Attributes)
			if (Attribute.GetProperty() == Property) return &Attribute.Input;
		return nullptr;
	}

	auto DMaterialExpression::IsInputConnectionRequired(int32 Index) const -> bool
	{
		const auto* Input = GetInput(Index);
		// Numeric inputs can use a retained constant or the definition's default.
		return Input && !GetNumericInputDefault(Index);
	}
#endif

	auto FMaterialPropertyInputs::Find(EMaterialProperty Property) const -> const FMaterialNumericInput*
	{
		switch (Property)
		{
		case EMaterialProperty::MP_BaseColor: return &BaseColor;
		case EMaterialProperty::MP_Normal: return &Normal;
		case EMaterialProperty::MP_Metallic: return &Metallic;
		case EMaterialProperty::MP_Roughness: return &Roughness;
		case EMaterialProperty::MP_AmbientOcclusion: return &AmbientOcclusion;
		case EMaterialProperty::MP_EmissiveColor: return &EmissiveColor;
		case EMaterialProperty::MP_Opacity: return &Opacity;
		case EMaterialProperty::MP_OpacityMask: return &OpacityMask;
		case EMaterialProperty::MP_WorldPositionOffset: return &WorldPositionOffset;
		case EMaterialProperty::MP_Specular: return &Specular;
		case EMaterialProperty::MP_ClearCoat: return &ClearCoat;
		case EMaterialProperty::MP_ClearCoatRoughness: return &ClearCoatRoughness;
		case EMaterialProperty::MP_Refraction: return &Refraction;
		default: return nullptr;
		}
	}

	auto FMaterialRootInputs::FindInvalidConstantWidth() const -> std::optional<EMaterialProperty>
	{
		for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
			if (Get(Field.Property).Constant.size() != uint32(Field.Semantics.Type) + 1) return Field.Property;
		return std::nullopt;
	}

	FMaterialInputDescription::FMaterialInputDescription(const FMaterialExpressionInput& Packed)
		: Connection(&Packed), Type(EMaterialProgramValueType::MaterialAttributes), Name("Material Attributes") {}

	FMaterialInputDescription::FMaterialInputDescription(EMaterialProperty Property, FMaterialNumericInputView Input)
		: Connection(&Input.Connection), Numeric(Input)
	{
		const auto* Field = FMaterialAttributeDefinitionMap::Find(Property);
		check(Field);
		Type = Field->Semantics.Type;
		Name = Field->Name;
	}

	auto FMaterialRootInputs::GetExpressionInputDescription(EMaterialProperty Property) const -> std::optional<FMaterialInputDescription>
	{
		if (Property == EMaterialProperty::MP_MaterialAttributes)
			return FMaterialInputDescription{Attributes};
		const auto* Input = Properties.Find(Property);
		if (!Input) return std::nullopt;
		return FMaterialInputDescription{Property, *Input};
	}

	auto FMaterialRootInputs::GetExpressionInputForProperty(EMaterialProperty Property) const -> const FMaterialExpressionInput*
	{
		const auto Description = GetExpressionInputDescription(Property);
		return Description ? Description->Connection : nullptr;
	}

	static auto CaptureBindings(const auto& Root) -> FMaterialOutputBindings
	{
		const auto& Attributes = *Root.GetExpressionInputForProperty(EMaterialProperty::MP_MaterialAttributes);
		FMaterialOutputBindings Result{Root.UsesMaterialAttributes(), Attributes.GetExpressionId(), Attributes.OutputIndex};
		Result.Properties.reserve(FMaterialAttributeDefinitionMap::GetDefinitions().size());
		for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
		{
			const auto Input = Root.GetNumericInputForProperty(Field.Property);
			Result.Properties.push_back({Input->Connection.GetExpressionId(), Input->Connection.OutputIndex,
				Input->UseConstant, {Input->Constant.begin(), Input->Constant.end()}});
		}
		return Result;
	}
	auto CaptureMaterialOutputBindings(const FMaterialRootInputs& Root) -> FMaterialOutputBindings
	{
		return CaptureBindings(Root);
	}
#if DURIN_WITH_EDITOR
	auto CaptureMaterialOutputBindings(const DMaterial& Material) -> FMaterialOutputBindings
	{
		return CaptureBindings(Material);
	}

	namespace
	{
		auto SameAuthoredFields(const DStructBase& Type, const void* Left, const void* Right) -> bool;

		auto SameField(const FProperty& Field, const void* Left, const void* Right, uint32 Index) -> bool
		{
			if (Field.GetKind() == DurinCodeGen::EPropertyGenFlags::Struct)
			{
				const auto* Type = static_cast<const FStructProperty&>(Field).GetStruct();
				const void* A = Field.GetValuePtr(Left, Index);
				const void* B = Field.GetValuePtr(Right, Index);
				if (Type == FMaterialExpressionInput::StaticStruct())
				{
					const auto& L = *static_cast<const FMaterialExpressionInput*>(A);
					const auto& R = *static_cast<const FMaterialExpressionInput*>(B);
					return L.IsConnected() == R.IsConnected() && L.GetExpressionId() == R.GetExpressionId()
						&& L.OutputIndex == R.OutputIndex;
				}
				if (ArePropertyValuesIdentical(&Field, Left, Index, Right, Index)) return true;
				// Only reflected structs with fields can contain a nested connection.
				return Type && SameAuthoredFields(*Type, A, B);
			}
			if (Field.GetKind() == DurinCodeGen::EPropertyGenFlags::Array)
			{
				const auto& Array = static_cast<const FArrayProperty&>(Field);
				uint64 LeftCount = 0, RightCount = 0;
				if (Array.GetNum(Left, LeftCount, Index) != EContainerOpResult::Success
					|| Array.GetNum(Right, RightCount, Index) != EContainerOpResult::Success || LeftCount != RightCount) return false;
				for (uint64 I = 0; I < LeftCount; ++I)
					if (!SameField(*Array.GetInner(), Array.GetElementPtr(Left, I, Index), Array.GetElementPtr(Right, I, Index), 0)) return false;
				return true;
			}
			return ArePropertyValuesIdentical(&Field, Left, Index, Right, Index);
		}

		auto SameAuthoredFields(const DStructBase& Type, const void* Left, const void* Right) -> bool
		{
			bool Equal = true, HasFields = false;
			Type.ForEachProperty([&](FProperty* Field) {
				if (Field->NamePrivate == FName("EditorLayout")) return;
				HasFields = true;
				for (uint32 I = 0; Equal && I < Field->GetArrayDim(); ++I) Equal = SameField(*Field, Left, Right, I);
			});
			return HasFields && Equal;
		}
	}

	auto HaveSameMaterialExpressionFields(DMaterialExpression& Left, DMaterialExpression& Right) -> bool
	{
		return Left.GetClass() == Right.GetClass() && SameAuthoredFields(*Left.GetClass(), &Left, &Right);
	}

	auto CaptureMaterialExpressionProperties(const DMaterialExpression& Expression,
		std::vector<FPropertyValueSnapshotPayload>& OutProperties) -> bool
	{
		bool bValid = true;
		Expression.GetClass()->ForEachProperty([&](FProperty* Property) {
			if (Property->NamePrivate == FName("EditorLayout")) return;
			for (uint32 Index = 0; Index < Property->GetArrayDim(); ++Index)
			{
				auto& Payload = OutProperties.emplace_back();
				bValid &= CapturePropertyValuePayload(Property, &Expression, Index, Payload).has_value();
			}
		});
		return bValid;
	}
#endif

	FMaterialExpressionInput::FMaterialExpressionInput(DMaterialExpression* Upstream, int32 Index, FGuid NamedOutput)
		: FMaterialExpressionInput(Upstream, Index)
	{
		if (!NamedOutput.IsValid()) return;
		OutputIndex = -1;
		if (Index != 0) return;
		if (const auto* Call = Cast<DMaterialExpressionFunctionCall>(Upstream))
		{
			const auto It = std::ranges::find(Call->FunctionOutputs, NamedOutput, &FMaterialFunctionOutputBinding::OutputId);
			if (It != Call->FunctionOutputs.end()) OutputIndex = static_cast<int32>(It - Call->FunctionOutputs.begin());
		}
		else if (Cast<DMaterialExpressionGetMaterialAttributes>(Upstream))
		{
			if (const auto* Definition = FMaterialAttributeDefinitionMap::Find(NamedOutput))
				OutputIndex = static_cast<int32>(Definition->Property);
		}
	}

	auto FMaterialExpressionInput::GetOutputId() const -> FGuid
	{
		if (OutputIndex < 0) return {};
		if (const auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get()))
			return static_cast<size_t>(OutputIndex) < Call->FunctionOutputs.size() ? Call->FunctionOutputs[OutputIndex].OutputId : FGuid{};
		if (Cast<DMaterialExpressionGetMaterialAttributes>(Expression.Get()) && std::in_range<uint8>(OutputIndex))
			if (const auto* Definition = FMaterialAttributeDefinitionMap::Find(static_cast<EMaterialProperty>(OutputIndex)))
				return Definition->AttributeID;
		return {};
	}

	auto FMaterialExpressionInput::GetExpressionId() const -> FGuid
	{
		return Expression ? Expression->Id : FGuid{};
	}

	DMaterialExpressionGetMaterialAttributes::DMaterialExpressionGetMaterialAttributes(const FObjectInitializer& Initializer) : Super(Initializer)
	{
		for (const auto& Definition : FMaterialAttributeDefinitionMap::GetDefinitions()) AttributeIDs.push_back(Definition.AttributeID);
	}
#if DURIN_WITH_EDITOR
	auto DMaterialExpressionMakeMaterialAttributes::GetExpressionInputForProperty(EMaterialProperty Property) const -> const FMaterialExpressionInput*
	{
		switch (Property)
		{
		case EMaterialProperty::MP_BaseColor: return &BaseColor;
		case EMaterialProperty::MP_Normal: return &Normal;
		case EMaterialProperty::MP_Metallic: return &Metallic;
		case EMaterialProperty::MP_Roughness: return &Roughness;
		case EMaterialProperty::MP_AmbientOcclusion: return &AmbientOcclusion;
		case EMaterialProperty::MP_EmissiveColor: return &EmissiveColor;
		case EMaterialProperty::MP_Opacity: return &Opacity;
		case EMaterialProperty::MP_OpacityMask: return &OpacityMask;
		case EMaterialProperty::MP_WorldPositionOffset: return &WorldPositionOffset;
		case EMaterialProperty::MP_Specular: return &Specular;
		case EMaterialProperty::MP_ClearCoat: return &ClearCoat;
		case EMaterialProperty::MP_ClearCoatRoughness: return &ClearCoatRoughness;
		case EMaterialProperty::MP_Refraction: return &Refraction;
		default: return nullptr;
		}
	}

	auto DMaterialExpressionMakeMaterialAttributes::VisitStoredInputs(const FStoredInputVisitor& Visit) -> void
	{
		for (const auto& Definition : FMaterialAttributeDefinitionMap::GetDefinitions())
			Visit(static_cast<uint32>(Definition.Property), *GetExpressionInputForProperty(Definition.Property));
	}

	auto DMaterialExpressionSetMaterialAttributes::VisitStoredInputs(const FStoredInputVisitor& Visit) -> void
	{
		Super::VisitStoredInputs(Visit);
		for (auto& Attribute : Attributes)
			Visit(static_cast<uint32>(Attribute.GetProperty()) + 1, Attribute.Input);
	}
#endif

	auto DMaterialExpressionSetMaterialAttributes::Serialize(FStructuredArchive::FRecord& Record) -> void
	{
		auto& Ar = Record.GetArchive();
		if (!FMaterialOutputVersion::Serialize(Ar)) return;
		Super::Serialize(Record);
	}

	auto DMaterialExpressionMakeMaterialAttributes::Serialize(FStructuredArchive::FRecord& Record) -> void
	{
		auto& Ar = Record.GetArchive();
		if (!FMaterialOutputVersion::Serialize(Ar)) return;
		Super::Serialize(Record);
	}

	auto GetMaterialDomainInputProperties(EMaterialDomain Domain) -> std::span<const EMaterialProperty>
	{
		static const auto Surface = [] {
			std::vector<EMaterialProperty> Properties;
			for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions()) Properties.push_back(Field.Property);
			Properties.push_back(EMaterialProperty::MP_MaterialAttributes);
			return Properties;
		}();
		static constexpr std::array PostProcess{EMaterialProperty::MP_EmissiveColor, EMaterialProperty::MP_Opacity, EMaterialProperty::MP_MaterialAttributes};
		if (Domain == EMaterialDomain::PostProcess) return PostProcess;
		return Domain == EMaterialDomain::Surface ? std::span<const EMaterialProperty>(Surface) : std::span<const EMaterialProperty>{};
	}

	auto SupportsMaterialRootConstant(EMaterialProperty Property) -> bool
	{
		return Property != EMaterialProperty::MP_Normal && Property != EMaterialProperty::MP_MaterialAttributes;
	}

	auto ReadMaterialNumericDefault(FMaterialNumericInputView Input, EMaterialProperty Property) -> std::vector<float>
	{
		const auto* Field = FMaterialAttributeDefinitionMap::Find(Property);
		if (!Field) return {};
		if (SupportsMaterialRootConstant(Property) && Input.UseConstant) return {Input.Constant.begin(), Input.Constant.end()};
		const auto& Value = Field->DefaultValue;
		const std::array Components{Value.X, Value.Y, Value.Z, Value.W};
		return {Components.begin(), Components.begin() + static_cast<uint32>(Field->Semantics.Type) + 1};
	}

	auto ReadMaterialOutputDefault(const FMaterialRootInputs& Outputs, EMaterialProperty Property) -> std::vector<float>
	{
		return FMaterialAttributeDefinitionMap::Find(Property) ? ReadMaterialNumericDefault(Outputs.Get(Property), Property) : std::vector<float>{};
	}

#if DURIN_WITH_EDITOR
	auto DMaterialExpression::PreEditChangeProperty(FPropertyEditProposal& Proposal) -> std::expected<void, FObjectValidationError>
	{
		if (auto Result = Super::PreEditChangeProperty(Proposal); !Result) return Result;
		if (!Proposal.DraftRootProperty || Proposal.DraftRootProperty != Proposal.MemberProperty
			|| !Proposal.DraftRootContainer || Proposal.MemberProperty->NamePrivate != FName("Value")) return {};

		const auto ValidateConstant = [&]<typename TExpression>() -> bool {
			if (!IsA(TExpression::StaticClass())) return true;
			using TValue = decltype(TExpression::Value);
			const auto& Value = *Proposal.DraftRootProperty->ContainerPtrToValuePtr<TValue>(
				Proposal.DraftRootContainer, Proposal.DraftRootArrayIndex);
			const auto IsRepresentable = [](double Component) {
				return std::abs(Component) <= std::numeric_limits<float>::max();
			};
			if constexpr (std::is_same_v<TValue, float>) return IsRepresentable(Value);
			else
			{
				for (decltype(Value.length()) Index = 0; Index < Value.length(); ++Index)
					if (!IsRepresentable(Value[Index])) return false;
				return true;
			}
		};
		if (ValidateConstant.template operator()<DMaterialExpressionScalarConstant>()
			&& ValidateConstant.template operator()<DMaterialExpressionVector2Constant>()
			&& ValidateConstant.template operator()<DMaterialExpressionVector3Constant>()
			&& ValidateConstant.template operator()<DMaterialExpressionVector4Constant>()) return {};
		return RejectPropertyEdit(*this, Proposal, EPropertyEditRejection::NonFiniteValue);
	}

	auto DMaterialExpression::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		Super::PostEditChangeProperty(Event);
		if (Event.Origin == EPropertyChangeOrigin::Undo || Event.Origin == EPropertyChangeOrigin::Redo) return;
		auto* Owner = GetOuter();
		if (Owner && (Owner->IsA(DMaterial::StaticClass()) || Owner->IsA(DMaterialFunction::StaticClass())))
		{
			if (Event.MemberProperty && Event.MemberProperty->NamePrivate == FName("EditorLayout"))
			{
				GetMaterialGraphChangeSource(*Owner).PublishPresentation(*Owner);
				return;
			}
			if (auto* Material = Cast<DMaterial>(Owner); Material && Event.MemberProperty && Event.MemberProperty->NamePrivate == "DefaultValue")
			{
				if (const auto* Parameter = Cast<DMaterialExpressionParameter>(this))
				{
					const auto* Current = Material->FindParameterDefinition(Parameter->Metadata.Id);
					if (Current && Current->Value.HasSameType(Parameter->GetParameterDefinition().Value))
						return Material->PostEditChangeProperty(Event);
				}
			}
			auto OwnerEvent = Event;
			OwnerEvent.MemberProperty = (Cast<DMaterial>(Owner) ? DMaterialEditorOnlyData::StaticClass() : DMaterialFunctionEditorOnlyData::StaticClass())->FindPropertyByName("ExpressionCollection");
			Owner->PostEditChangeProperty(OwnerEvent);
		}
	}

	auto DMaterialExpressionParameter::SetParameterDefinition(const FMaterialParameterDefinition& Definition) -> std::expected<void, std::string>
	{
		const auto ExpectedType = GetParameterDefinition().Type;
		if (ExpectedType != Definition.Type)
		{
			return std::unexpected(std::format("{} [parameter {}]", "Material declaration type is invalid.", Definition.Id.ToString()));
		}
		const auto Validation = ValidateMaterialParameterDefinitions(std::span(&Definition, 1));
		if (!Validation) return std::unexpected(std::format("{} [parameter {}]", GetMaterialParameterErrorText(Validation.Error), Validation.ParameterId.ToString()));
		if (auto* Parameter = Cast<DMaterialExpressionScalarParameter>(this))
		{
			Parameter->DefaultValue = Definition.Value.GetScalar();
			Parameter->bHasRange = Definition.bHasRange;
			Parameter->MinimumValue = Definition.MinimumValue;
			Parameter->MaximumValue = Definition.MaximumValue;
		}
		else if (auto* Parameter = Cast<DMaterialExpressionVector4Parameter>(this)) Parameter->DefaultValue = Definition.Value.GetVector4();
		else if (auto* Parameter = Cast<DMaterialExpressionTextureParameter>(this))
		{
			const auto& Texture = Definition.Value.GetTexture();
			Parameter->DefaultValue = Texture;
			Parameter->TextureUsage = Definition.TextureUsage;
		}
		else return std::unexpected(std::format("{} [parameter {}]", "Parameter expression has an unsupported type.", Definition.Id.ToString()));
		Metadata = {Definition.Id, Definition.Name, Definition.DisplayName, Definition.GroupName,
			Definition.SortOrder, Definition.Presentation};
		return {};
	}

	auto DMaterialExpressionParameter::MakeDefinition(EMaterialParameterType Type, FMaterialParameterValue Value) const
		-> FMaterialParameterDefinition
	{
		return {.Id = Metadata.Id, .Name = Metadata.Name, .Type = Type, .Value = std::move(Value),
			.DisplayName = Metadata.DisplayName, .GroupName = Metadata.GroupName,
			.SortOrder = Metadata.SortOrder, .Presentation = Metadata.Presentation};
	}

	template<typename TParameter, typename TValue>
	static auto SetExpressionDefault(TParameter& Parameter, const TValue& Value, const FMaterialParameterMetadata& Meta,
		EMaterialExpressionSetParameterValueFlags Flags) -> bool
	{
		if (Parameter.DefaultValue != Value)
		{
			Parameter.DefaultValue = Value;
			if (EnumHasAnyFlags(Flags, EMaterialExpressionSetParameterValueFlags::SendPostEditChangeProperty))
			{
				const auto* Property = Parameter.GetClass()->FindPropertyByName("DefaultValue");
				require(Property);
				Parameter.PostEditChangeProperty({.MemberProperty = Property, .LeafProperty = Property});
			}
		}
		if (EnumHasAnyFlags(Flags, EMaterialExpressionSetParameterValueFlags::AssignGroupAndSortPriority))
		{
			Parameter.Metadata.GroupName = Meta.Group;
			Parameter.Metadata.SortOrder = Meta.SortPriority;
		}
		return true;
	}

	auto DMaterialExpressionScalarParameter::SetParameterValue(const FName& Name, const FMaterialParameterMetadata& Meta,
		EMaterialExpressionSetParameterValueFlags Flags) -> bool
	{
		if (Name != Metadata.Name || Meta.Value.GetType() != EMaterialParameterType::Scalar) return false;
		return SetExpressionDefault(*this, Meta.Value.GetScalar(), Meta, Flags);
	}

	auto DMaterialExpressionVector4Parameter::SetParameterValue(const FName& Name, const FMaterialParameterMetadata& Meta,
		EMaterialExpressionSetParameterValueFlags Flags) -> bool
	{
		if (Name != Metadata.Name || Meta.Value.GetType() != EMaterialParameterType::Vector4) return false;
		return SetExpressionDefault(*this, Meta.Value.GetVector4(), Meta, Flags);
	}

	auto DMaterialExpressionTextureParameter::SetParameterValue(const FName& Name, const FMaterialParameterMetadata& Meta,
		EMaterialExpressionSetParameterValueFlags Flags) -> bool
	{
		if (Name != Metadata.Name || Meta.Value.GetType() != EMaterialParameterType::Texture) return false;
		if (Meta.Value.GetTexture().Dimension != DefaultValue.Dimension) return false;
		return SetExpressionDefault(*this, Meta.Value.GetTexture(), Meta, Flags);
	}

	auto DMaterialExpressionScalarParameter::GetParameterDefinition() const -> FMaterialParameterDefinition
	{
		auto Definition = MakeDefinition(EMaterialParameterType::Scalar, FMaterialParameterValue::MakeScalar(DefaultValue));
		Definition.bHasRange = bHasRange;
		Definition.MinimumValue = MinimumValue;
		Definition.MaximumValue = MaximumValue;
		return Definition;
	}

	auto DMaterialExpressionVector4Parameter::GetParameterDefinition() const -> FMaterialParameterDefinition
	{
		auto Definition = MakeDefinition(EMaterialParameterType::Vector4, FMaterialParameterValue::MakeVector4(DefaultValue));
		return Definition;
	}

	auto DMaterialExpressionTextureParameter::GetParameterDefinition() const -> FMaterialParameterDefinition
	{
		auto Definition = MakeDefinition(EMaterialParameterType::Texture, FMaterialParameterValue(DefaultValue));
		Definition.TextureUsage = TextureUsage;
		return Definition;
	}
#endif

}
