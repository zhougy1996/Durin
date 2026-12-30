#include "Materials/MaterialObjectValidation.h"
#include "Materials/MaterialShaderMap.h"
#include "DObject/ObjectDelegates.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialUpdateContext.h"
#include "Materials/ObjectCacheContext.h"
#include "Materials/Material.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "MaterialExpressionOwnership.h"
#include "Materials/MaterialExpressionEditing.h"
#include "Materials/MaterialFunctionInterface.h"

#include "Asset/Asset.h"
#include "DObject/Archive.h"
#include "DObject/Package.h"
#include "DObject/StrongObjectPtr.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
#if DURIN_WITH_EDITORONLY_DATA
	namespace
	{
		auto Components(float& Scalar) -> std::span<float> { return {&Scalar, 1}; }
		auto Components(const float& Scalar) -> std::span<const float> { return {&Scalar, 1}; }
		auto Components(float (&Vector)[3]) -> std::span<float> { return Vector; }
		auto Components(const float (&Vector)[3]) -> std::span<const float> { return Vector; }

		auto View(const auto& Field) -> FMaterialNumericInputView
		{
			return {Field.Connection, Field.UseConstant, Components(Field.Constant)};
		}
		void Assign(auto& Field, const FMaterialNumericInput& Input)
		{
			auto Target = Components(Field.Constant);
			check(Target.size() == Input.Constant.size());
			Field.Connection = Input.Connection;
			Field.UseConstant = Input.UseConstant;
			std::ranges::copy(Input.Constant, Target.begin());
		}
	}
	void DMaterial::VisitNumericField(auto& Owner, EMaterialProperty Property, auto&& Visit)
	{
		switch (Property)
		{
		case EMaterialProperty::MP_BaseColor: Visit(Owner.BaseColor); break;
		case EMaterialProperty::MP_Normal: Visit(Owner.Normal); break;
		case EMaterialProperty::MP_Metallic: Visit(Owner.Metallic); break;
		case EMaterialProperty::MP_Roughness: Visit(Owner.Roughness); break;
		case EMaterialProperty::MP_AmbientOcclusion: Visit(Owner.AmbientOcclusion); break;
		case EMaterialProperty::MP_EmissiveColor: Visit(Owner.EmissiveColor); break;
		case EMaterialProperty::MP_Opacity: Visit(Owner.Opacity); break;
		case EMaterialProperty::MP_OpacityMask: Visit(Owner.OpacityMask); break;
		case EMaterialProperty::MP_WorldPositionOffset: Visit(Owner.WorldPositionOffset); break;
		case EMaterialProperty::MP_Specular: Visit(Owner.Specular); break;
		case EMaterialProperty::MP_ClearCoat: Visit(Owner.ClearCoat); break;
		case EMaterialProperty::MP_ClearCoatRoughness: Visit(Owner.ClearCoatRoughness); break;
		case EMaterialProperty::MP_Refraction: Visit(Owner.Refraction); break;
		default: break;
		}
	}

	auto DMaterial::GetNumericInputForProperty(EMaterialProperty Property) const -> std::optional<FMaterialNumericInputView>
	{
		const auto Description = GetExpressionInputDescription(Property);
		return Description ? Description->Numeric : std::nullopt;
	}


	void DMaterial::ApplyRootInputs(FMaterialRootInputs Inputs)
	{
		for (const auto& Definition : FMaterialAttributeDefinitionMap::GetDefinitions())
			VisitNumericField(*GetEditorOnlyData(), Definition.Property, [&](auto& Field) { Assign(Field, Inputs.Get(Definition.Property)); });
		GetEditorOnlyData()->MaterialAttributes = Inputs.Attributes;
		bUseMaterialAttributes = Inputs.bUseMaterialAttributes;
	}

	auto DMaterial::CaptureRootInputs() const -> FMaterialRootInputs
	{
		FMaterialRootInputs Result;
		if (!GetEditorOnlyData()) return Result;
		Result.Attributes = GetEditorOnlyData()->MaterialAttributes;
		Result.bUseMaterialAttributes = bUseMaterialAttributes;
		for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
			Result.Get(Field.Property) = GetNumericInputForProperty(Field.Property)->Capture();
		return Result;
	}

	auto DMaterial::GetExpressionInputForProperty(EMaterialProperty Property) const -> const FMaterialExpressionInput*
	{
		const auto Description = GetExpressionInputDescription(Property);
		return Description ? Description->Connection : nullptr;
	}

	auto DMaterial::GetExpressionInputDescription(EMaterialProperty Property) const -> std::optional<FMaterialInputDescription>
	{
		if (!GetEditorOnlyData())
		{
			static const FMaterialRootInputs Defaults;
			return Defaults.GetExpressionInputDescription(Property);
		}
		if (Property == EMaterialProperty::MP_MaterialAttributes)
			return FMaterialInputDescription{GetEditorOnlyData()->MaterialAttributes};
		std::optional<FMaterialInputDescription> Result;
		VisitNumericField(*GetEditorOnlyData(), Property, [&](const auto& Input) {
			Result.emplace(Property, View(Input));
		});
		return Result;
	}

	void DMaterial::SetRootPosition(int32 X, int32 Y)
	{
		if (EditorX == X && EditorY == Y) return;
		EditorX = X;
		EditorY = Y;
		MarkPackageDirty();
		GraphChanges.PublishPositions(*this, {}, true);
	}
#endif

	auto DMaterial::ValidateLoadedObjectGraph(const FObjectGraphLoadContext& Context) const -> std::expected<void, FObjectValidationError>
	{
		if (const auto Validation = ValidateMaterialStaticProperties(StaticProperties); !Validation)
			return RejectMaterialObjectGraph(GetObjectPath(), {{.Message = Validation.error()}});
		if (GetMaterialDomainInputProperties(Domain).empty())
			return RejectMaterialObjectGraph(GetObjectPath(), {{.Message = "Unsupported material domain."}});
		if (Context.bCooked && CookedProgramData.HasData()) return {};
		if (Context.bCooked)
			return RejectMaterialObjectGraph(GetObjectPath(), {{.Message = "Material cooked program is unavailable."}});
#if DURIN_WITH_EDITORONLY_DATA
		if (!IsValid(GetEditorOnlyData()) || GetEditorOnlyData()->GetOuter() != this)
			return RejectLoadedObjectGraph(GetObjectPath(), "Material editor data is missing or wrongly owned.");
		if (const auto CandidateData = Private::BuildCachedExpressionData(*this, GetExpressionCollection()); CandidateData->Error)
			return RejectMaterialObjectGraph(GetObjectPath(), {*CandidateData->Error});
		const auto OwnershipError = Private::ValidateExpressionOwnership(*this, GetEditorOnlyData()->ExpressionCollection);
		if (!OwnershipError) return RejectMaterialObjectGraph(GetObjectPath(), {{.Message = OwnershipError.error()}});
		return {};
#else
		return RejectLoadedObjectGraph(GetObjectPath(),
			"Authored materials require editor-only data support.");
#endif
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterial::ApplyMaterialGraph(const DMaterial& Draft) -> FMaterialProgramValidationResult
	{
		auto Properties = Draft.GetStaticProperties();
		if (const auto Valid = ValidateMaterialConfiguration(Draft.Domain, Properties); !Valid)
			return {.Diagnostics = {{.Message = Valid.error()}}};
		Properties.GeometryUsage &= uint8(~4u);
		std::vector<DMaterialExpression*> Expressions;
		for (const auto& Expression : Draft.GetExpressionCollection().Expressions)
			Expressions.push_back(Expression.Get());
		return ReplaceMaterialGraph(Expressions, Draft.CaptureRootInputs(), {Draft.Domain, Properties}, Draft.GetRootPosition());
	}

	auto DMaterial::SetMaterialExpressions(std::span<DMaterialExpression* const> Expressions) -> FMaterialProgramValidationResult
	{
		return SetMaterialExpressions(Expressions, CaptureRootInputs());
	}

	auto DMaterial::SetMaterialExpressions(std::span<DMaterialExpression* const> Expressions, FMaterialRootInputs Outputs) -> FMaterialProgramValidationResult
	{
		return ReplaceMaterialGraph(Expressions, std::move(Outputs), {Domain, StaticProperties}, GetRootPosition());
	}

	auto DMaterial::ReplaceMaterialGraph(std::span<DMaterialExpression* const> Expressions, FMaterialRootInputs Outputs,
		const FMaterialConfiguration& Configuration, std::pair<int32, int32> RootPosition) -> FMaterialProgramValidationResult
	{
		check(IsInGameThread());
		if (!GetEditorOnlyData()) return {.Diagnostics = {{.Message = "Material editor data is unavailable."}}};
		FMaterialExpressionCollection Candidate;
		for (auto* Expression : Expressions) Candidate.Expressions.emplace_back(Expression);
		auto CandidateData = Private::BuildCachedExpressionData(*this, Candidate);
		if (CandidateData->Error) return {.Diagnostics = {*CandidateData->Error}};
		if (GetMaterialDomainInputProperties(Configuration.Domain).empty()) return {.Diagnostics = {{.Message = "Unsupported material domain."}}};
		if (Outputs.FindInvalidConstantWidth()) return {.Diagnostics = {{.Message = "Material root has an invalid constant width."}}};
		auto Result = Private::ReplaceOwnedExpressions(*this, GetEditorOnlyData()->ExpressionCollection, Expressions, &Outputs);
		if (!Result) return Result;
		// Commit every authored field before package, parameter, graph, or property listeners can run.
		ApplyRootInputs(std::move(Outputs));
		Domain = Configuration.Domain;
		StaticProperties = Configuration.Properties;
		PublishedConfiguration = Configuration;
		std::tie(EditorX, EditorY) = RootPosition;
		FMaterialUpdateContext Updates;
		FObjectCacheContext Context(Updates);
		CachedExpressionData = std::move(CandidateData);
		AdvanceAuthoredRevision(&Context);
		ScheduleMaterialEdit(&Context);
		MarkPackageDirty();
		Updates.CommitEdit(Context, *this, true);
		GraphChanges.Publish(*this);
		NotifyObjectPropertyChanged(*this, {});
		return Result;
	}
#endif
}
