#if DURIN_WITH_EDITOR
#include "MaterialIRBuilder.h"
#include "Materials/MaterialParameters.h"
#include "Serialization/BinaryFormat.h"
#include "MaterialExpressionGraphBuilder.h"
#include "Materials/MaterialExpressionPins.h"
#include "MaterialShaderMapInputs.h"
#include "MaterialShaderMapLayout.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionCustomOutput.h"
#include "Materials/MaterialShaderMap.h"
#include "Asset/Asset.h"
#include "Asset/Load.h"

#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"
#include "MaterialExpressionOwnership.h"
#include "Materials/MaterialInstance.h"
#include "CoreGlobals.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	template<typename RootOwner>
	auto MIR::FGraphBuilderImpl::FinishSurface(const RootOwner& Outputs,
		EMaterialDomain Domain, FValueRef PreviewOutput)
		-> MIR::FBuildResult
	{
		if (Domain > EMaterialDomain::PostProcess) { Fail("Unsupported material domain."); return Finish(); }
		Module.Domain = Domain;
		const auto& Required = CompileInputs.Layout->RequiredAttributes;
		const auto& Attributes = *Outputs.GetExpressionInputDescription(EMaterialProperty::MP_MaterialAttributes)->Connection;
		const bool UseAttributes = Outputs.UsesMaterialAttributes();
		if (UseAttributes && !Attributes.IsConnected() && Attributes.OutputIndex != 0)
		{ Fail("Disconnected material attributes input has an output selector."); return Finish(); }
		const FAttributes* Aggregate = nullptr;
		if (UseAttributes && Attributes.IsConnected() && !Required.empty())
			Aggregate = Emitter.ResolveAttributes(Attributes);
		for (const auto& Definition : FMaterialAttributeDefinitionMap::GetDefinitions())
		{
			if (!Required.contains(Definition.AttributeID)) continue;
			auto& Root = Module.Attribute(Definition.Property);
			FValueRef Ref = nullptr;
			if (!UseAttributes)
			{
				const auto Description = Outputs.GetExpressionInputDescription(Definition.Property);
				const auto& Stored = *Description->Numeric;
				const auto& Link = Stored.Connection;
				const auto Width = uint32(Description->Type) + 1;
				if (Stored.Constant.size() != Width || !std::ranges::all_of(Stored.Constant, [](float V) { return std::isfinite(V); })
					|| (!Link.IsConnected() && Link.OutputIndex != 0))
				{ Fail("Material attribute has an invalid selector or retained default."); break; }
				if (SupportsMaterialRootConstant(Definition.Property) && Stored.UseConstant) Root.Literal = {Stored.Constant[0], Width > 1 ? Stored.Constant[1] : 0.f,
					Width > 2 ? Stored.Constant[2] : 0.f, Width > 3 ? Stored.Constant[3] : 0.f};
				if (Link.IsConnected()) Ref = Emitter.ResolveValue(Link);
			}
			if (Aggregate) Ref = (*Aggregate)[uint32(Definition.Property)];
			if (!UseAttributes && PreviewOutput && Definition.Property == EMaterialProperty::MP_EmissiveColor)
				Ref = PreviewOutput;
			if (!Ref || !Result.Diagnostics.empty()) continue;
			if (!UseAttributes && MaterialAttributeAllowsImplicitCast(Definition.Property)
				&& CanValidCast(Ref->ResultType, Root.Type))
				Ref = Emitter.ValidCast(Ref, Root.Type);
			if (!Ref) break;
			const auto Actual = Ref->GetSemantics();
			const bool Compatible = Actual.Type == Definition.Semantics.Type && MaterialStagesContain(Actual.Stages, Definition.Semantics.Stages);
			if (!Compatible)
			{
				Result.Diagnostics.push_back({
					.Message = Actual.Type != Root.Type
						? std::format("Material output source has an incompatible type. [expected type {}] [actual type {}]", uint8(Root.Type), uint8(Actual.Type))
						: "Material output source has an incompatible evaluation stage.",
					.AttributeID = Definition.AttributeID});
				break;
			}
			const auto Index = BindRoot(Ref);
			if (!Index) break;
			Root.ExpressionIndex = *Index;
			Root.bExpression = true;
		}
		return Finish();
	}

	auto MIR::FGraphBuilderImpl::FunctionPreviewInput(EMaterialProgramValueType Type) -> FExpressionValue
	{
		using T = EMaterialProgramValueType;
		constexpr std::array<float, 4> Zero{};
		if (Type <= T::Float4) return Emitter.Literal(std::span(Zero).first(static_cast<size_t>(Type) + 1));
		if (Type == T::Texture2D || Type == T::TextureCube)
			return Fail("Function preview requires a connected texture resource.");
		if (Type == T::MaterialAttributes)
			return Emitter.AttributeDefaults({});
		return Fail("The preview input type is unsupported.");
	}

	auto MIR::FGraphBuilderImpl::FunctionPreviewColor(const FExpressionValue& Value, EMaterialProgramValueType Type) -> FValueRef
	{
		using T = EMaterialProgramValueType;
		if (!Result.Diagnostics.empty()) return {};
		const auto Ref = Value.GetRef();
		if (!Ref) return Fail("The preview output has no renderable value.");
		if (Type == T::Float2)
		{
			const auto X = Emitter.Channel(Ref, 0);
			const auto Y = Emitter.Channel(Ref, 1);
			return Emitter.Vector3(X, Y, Emitter.Constant(0.f));
		}
		if (Type == T::Texture2D || Type == T::TextureCube)
		{
			const bool bCube = Type == T::TextureCube;
			const auto Coordinate = bCube ? Emitter.Literal(std::array{1.f, 0.f, 0.f}) : Emitter.UVChannel(0);
			const auto Sample = Emitter.Emit(FTextureRead{T::Float4, EMaterialTextureReadMode::Implicit,
				bCube ? ETexture::TextureSampleCube : ETexture::TextureSample2D}, {Ref, Coordinate});
			return Emitter.ValidCast(Sample, T::Float3);
		}
		return Emitter.ValidCast(Ref, T::Float3);
	}

	auto MIR::FGraphBuilderImpl::FinishFunctionPreview(const DMaterialFunction& Preview,
		FGuid OutputId) -> FBuildResult
	{
		RootContext.Function = &Preview;
		RegisterFunction(&Preview);
		if (!Result.Diagnostics.empty()) return Finish();
		auto* Terminal = Preview.FindOutputTerminal(OutputId);
		if (!Terminal)
		{
			Fail("The preview output no longer exists.");
			return Finish();
		}
		const auto& Output = Terminal->Port;
		const auto OutputValue = Resolve({Terminal});
		FMaterialRootInputs Roots;
		Roots.bUseMaterialAttributes = Output.Type == EMaterialProgramValueType::MaterialAttributes;
		FValueRef PreviewValue = nullptr;
		if (Roots.bUseMaterialAttributes) Roots.Attributes = {Terminal};
		else PreviewValue = FunctionPreviewColor(OutputValue, Output.Type);
		if (!Result.Diagnostics.empty()) return Finish();
		return FinishSurface(Roots, EMaterialDomain::Surface, PreviewValue);
	}

	auto BuildMaterialGraph(const DMaterial& Owner, const FMaterialShaderMapInputs& Inputs) -> MIR::FBuildResult
	{
		const auto& CustomOutputs = Inputs.Layout->RequiredCustomOutputs;
		MIR::FGraphBuilderImpl Context(Inputs);
		if (const auto* Function = Owner.GetFunctionPreviewSource())
			return Context.FinishFunctionPreview(*Function, Owner.GetFunctionPreviewOutput());
		for (const auto& Expression : Owner.GetExpressionCollection().Expressions)
		{
			const auto* Output = Cast<DMaterialExpressionCustomOutput>(Expression.Get());
			if (!Output) continue;
			const auto Name = Output->GetFunctionName();
			if (!std::ranges::contains(CustomOutputs, Name, &FMaterialCustomOutputDefinition::FunctionName))
				return {.Diagnostics = {{.NodeId = Output->Id,
					.Message = std::format("{} is incompatible with the selected shading model.", Name)}}};
			Context.BuildExpression(*Output);
		}
		auto Built = Context.FinishSurface(Owner, Owner.GetDomain());
		if (Built.Diagnostics.empty())
		{
			for (const auto& Family : CustomOutputs)
				for (const auto& Slot : Family.Outputs)
					if (!std::ranges::contains(Built.IR.GetCustomOutputRoots(), Slot.Id, &MIR::FModule::FAttributeRoot::AttributeID))
						return {.Diagnostics = {{.Message = std::format("The selected shading model requires {}.", Family.FunctionName)}}};
		}
		return Built;
	}

	auto FMaterialCachedExpressionData::IsCurrent() const -> bool
	{
		for (const auto& Stamp : Functions)
		{
			const auto* Owner = Cast<DMaterialFunction>(Stamp.Owner.ResolveObjectPtr());
			if (!Owner || Owner->GetStateId() != Stamp.StateId || Owner->GetObjectPath() != Stamp.AssetPath) return false;
		}
		return std::ranges::all_of(Collections, [](const FCollection& Stamp) {
			const auto* Asset = Cast<DMaterialParameterCollection>(Stamp.Owner.Get());
			return IsValid(Asset) && Asset->GetSchemaRevision() == Stamp.Schema
				&& Asset->GetDefaultsRevision() == Stamp.Defaults && Asset->GetObjectPath() == Stamp.Path;
		});
	}

	auto DMaterial::RebuildCachedExpressionData() const -> std::shared_ptr<FMaterialCachedExpressionData>
	{
		auto Candidate = Private::BuildCachedExpressionData(*this, GetExpressionCollection());
		if (Candidate->Error) DURIN_ERROR("Cannot refresh material '{}': {}", GetObjectPath(), Candidate->Error->Message);
		return Candidate;
	}

	auto DMaterial::GetCachedExpressionData() const -> std::shared_ptr<const FMaterialCachedExpressionData>
	{
		if (GIsGameThreadIdInitialized) CheckGameThread();
		if (!CachedExpressionData->IsCurrent()) CachedExpressionData = RebuildCachedExpressionData();
		return CachedExpressionData;
	}

	auto DMaterial::GetFunctionPreviewSource() const -> DMaterialFunction*
	{
		return FunctionPreviewSource.Get();
	}

	auto DMaterial::SetFunctionPreview(DMaterialFunction& Function, FGuid Output) -> std::expected<void, std::string>
	{
		check(IsInGameThread());
		if (!HasAnyObjectFlags(EObjectFlags::Transient) || !GetExpressionCollection().Expressions.empty()
			|| GetDomain() != EMaterialDomain::Surface)
			return std::unexpected("A function preview requires an empty transient surface material.");
		const auto* Terminal = Function.FindOutputTerminal(Output);
		if (!Terminal) return std::unexpected("The preview output no longer exists.");
		if (Terminal->Port.Type > EMaterialProgramValueType::MaterialAttributes)
			return std::unexpected("The preview output type is unsupported.");
		auto CandidateData = Private::BuildCachedExpressionData(*this, GetExpressionCollection(), {.Preview = &Function});
		if (CandidateData->Error) return std::unexpected(CandidateData->Error->Message);
		FMaterialStaticProperties Properties;
		if (Terminal->Port.Type != EMaterialProgramValueType::MaterialAttributes) Properties.ShadingModel = EMaterialShadingModel::Unlit;
		bIsPreviewMaterial = true;
		if (const auto Applied = SetStaticProperties(Properties); !Applied) return Applied;
		CachedExpressionData = std::move(CandidateData);
		FunctionPreviewSource = &Function;
		FunctionPreviewOutput = Output;
		AdvanceAuthoredRevision();
		return {};
	}

	auto ResolveMaterialCollection(const DMaterialInterface& Material, const FMaterialParameterCollectionLayout& Schema)
		-> std::expected<FMaterialParameterCollectionLayout, std::string>
	{
		if (const auto* Base = Material.GetMaterial())
		{
			const auto Summary = Base->GetCachedExpressionData();
			for (const auto& Stamp : Summary->Collections)
			{
				auto* Asset = Cast<DMaterialParameterCollection>(Stamp.Owner.Get());
				if (!IsValid(Asset) || Asset->GetCollectionId() != Schema.CollectionId) continue;
				auto Current = Asset->BuildLayout();
				if (Current && Schema.HasCompatibleSchema(*Current)) return std::move(*Current);
				return std::unexpected(std::format("Material parameter collection {} schema differs from the shader map.", Schema.CollectionId.ToString()));
			}
		}
		return std::unexpected(std::format("Missing material parameter collection {}.", Schema.CollectionId.ToString()));
	}

}
#endif
