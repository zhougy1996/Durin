#include "Materials/MaterialBindingSchema.h"
#include "MaterialIRBuilder.h"
#include "Shader/MaterialShader.h"
#include "ShaderCore.h"
#include "MaterialTranslatedProgram.h"
#include "Hash/CanonicalHash.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/ShaderCompilingManager.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Materials/MaterialAttributeDefinitionMap.h"

#include "Materials/MaterialTypes.h"
#include "Materials/MaterialRenderTypes.h"

namespace Durin
{
	namespace
	{
		auto UsesAuthoredSpecular(const MIR::FModule& IR, const MIR::FModule::FAttributeRoot& Root) -> bool
		{
			if (!Root.bExpression) return Root.Literal != FMaterialProgramLiteral{.5f};
			return !MIR::Matches(IR.GetValues()[Root.ExpressionIndex].GetOperation(), MIR::FConstant{})
				|| IR.GetValues()[Root.ExpressionIndex].Get<MIR::FConstant>().Literal != FMaterialProgramLiteral{.5f};
		}

		auto SlangType(EMaterialProgramValueType Type) -> std::string_view
		{
			switch (Type)
			{
			case EMaterialProgramValueType::Float: return "float";
			case EMaterialProgramValueType::Float2: return "float2";
			case EMaterialProgramValueType::Float3: return "float3";
			case EMaterialProgramValueType::Float4: return "float4";
			case EMaterialProgramValueType::Texture2D:
				return "Texture2D<float4>";
			case EMaterialProgramValueType::TextureCube: return "TextureCube<float4>";
			case EMaterialProgramValueType::MaterialAttributes:
			case EMaterialProgramValueType::StaticBool: return {};
			}
			return {};
		}

		auto FloatExpression(float Value) -> std::string
		{
			const uint32 Bits = Value == 0.0f
				? 0u : std::bit_cast<uint32>(Value);
			return std::format("asfloat(0x{:08x}u)", Bits);
		}

		auto LiteralExpression(EMaterialProgramValueType Type, const FMaterialProgramLiteral& Literal) -> std::string
		{
			std::array Values{Literal.X, Literal.Y, Literal.Z, Literal.W};
			const uint32 Width = static_cast<uint32>(Type) + 1;
			if (Width == 1) return FloatExpression(Values[0]);
			std::string Result = std::format("{}(", SlangType(Type));
			for (uint32 Index = 0; Index < Width; ++Index)
			{
				if (Index) Result += ", ";
				Result += FloatExpression(Values[Index]);
			}
			return Result + ")";
		}

		auto MakeDiagnostic(std::string Message) -> FMaterialProgramDiagnostic
		{
			return {.Message = std::move(Message)};
		}
	}

    auto ValidateMaterialEvaluationDomain(const MIR::FModule& IR) -> std::expected<void, std::string>
    {
        for (const auto& Node : IR.GetValues().View())
        {
			if ((MIR::Matches(Node.GetOperation(), MIR::ESceneTexture::SceneTexture) || MIR::Matches(Node.GetOperation(), MIR::ESceneTexture::SceneDepth)) && IR.Domain != EMaterialDomain::PostProcess)
			return std::unexpected("Scene textures require the PostProcess domain.");
			if (IR.Domain == EMaterialDomain::PostProcess && (MIR::Matches(Node.GetOperation(), MIR::EExternal::CameraVector) || MIR::Matches(Node.GetOperation(), MIR::EExternal::WorldPosition)
				|| MIR::Matches(Node.GetOperation(), MIR::EExternal::ObjectPosition) || MIR::Matches(Node.GetOperation(), MIR::EExternal::VertexNormal)
				|| MIR::Matches(Node.GetOperation(), MIR::ECustomData::PrimitiveCustomData) || MIR::Matches(Node.GetOperation(), MIR::ECustomData::InstanceCustomData)
				|| MIR::Matches(Node.GetOperation(), MIR::FVertexInterpolator{}) || MIR::Matches(Node.GetOperation(), MIR::EExternal::UVChannel)
				|| ((MIR::Matches(Node.GetOperation(), MIR::ETransform::TransformPosition) || MIR::Matches(Node.GetOperation(), MIR::ETransform::TransformDirection) || MIR::Matches(Node.GetOperation(), MIR::ETransform::TransformNormal))
					&& (Node.Get<MIR::FTransform>().Spaces.Source == EMaterialCoordinateSpace::Object || Node.Get<MIR::FTransform>().Spaces.Destination == EMaterialCoordinateSpace::Object
						|| Node.Get<MIR::FTransform>().Spaces.Source == EMaterialCoordinateSpace::Tangent || Node.Get<MIR::FTransform>().Spaces.Destination == EMaterialCoordinateSpace::Tangent))))
			return std::unexpected("PostProcess evaluation cannot require mesh or primitive context.");
        }
        return {};
    }
	static auto GenerateMaterialProgramSlangImpl(const MIR::FModule& IR,
		const FMaterialRenderLayout& Layout,
		std::span<const FMaterialParameterCollectionLayout> Collections,
		std::string& OutSource, const FLinkedMaterialEvaluation& Evaluation, const FMaterialShaderVariant* Variant = nullptr,
		const FMaterialShaderEntrySet* Selected = nullptr, const FMaterialShaderMapLayout::FEntry* Resolved = nullptr) -> std::expected<void, std::string>
	{
		const auto* Entry = Resolved ? Resolved->Descriptor : nullptr;
		OutSource.clear();
		if (!Resolved)
			if (const auto Domain = ValidateMaterialEvaluationDomain(IR); !Domain) return Domain;
		if (IR.Version != MaterialProgramFormatVersion
			|| IR.GetValues().size() > MaterialFunctionMaxExpandedNodes)
		{
			return std::unexpected("Invalid material IR for Slang generation.");
		}
		const bool VertexEntry = Entry && Entry->Frequency == EShaderFrequency::Vertex;
		const auto& Plan = Entry ? Evaluation.Entries.at(*Variant) : Evaluation.WholePixel;
		const bool PixelNeedsPrimitiveData = VertexEntry
			? Evaluation.bVertexSuppliesSceneInstanceId : Plan.Requirements.Context.bMaterialPrimitive;
		const auto& Interpolators = Evaluation.Interpolators;
		const auto GetRoot = [&](EMaterialProperty Property) -> const MIR::FModule::FAttributeRoot& {
			return *std::ranges::find(Plan.AttributeRoots, FMaterialAttributeDefinitionMap::GetID(Property),
				&MIR::FModule::FAttributeRoot::AttributeID);
		};
		if (Interpolators.size() > MaterialProgramMaxVertexInterpolators)
			return std::unexpected("Invalid material IR for Slang generation.");
		std::vector<FMaterialShaderEntryDescriptor> Descriptors;
		if (Entry) Descriptors.push_back(*Entry);
		else if (Selected)
			for (const auto& Name : *Selected)
			{
				const auto* Descriptor = FindMaterialShaderEntry(Name.ShaderType);
				if (!Descriptor) return std::unexpected("Material shader entry is unavailable: " + Name.ShaderType);
				Descriptors.push_back(*Descriptor);
			}
		else Descriptors = GetMaterialShaderEntries();
		std::set<std::string_view> Modules, VertexIncludes, PassSources;
		for (const auto& Descriptor : Descriptors)
		{
			if (Descriptor.Domain != IR.Domain) continue;
			if (!Descriptor.PassSource.empty()) PassSources.insert(Descriptor.PassSource);
			if (!Descriptor.VertexFactory) continue;
			const auto& Factory = Descriptor.VertexFactory->GetShaderDescription();
			Modules.insert(Factory.ShaderModules.begin(), Factory.ShaderModules.end());
			VertexIncludes.insert(Factory.MaterialEntryInclude);
		}
		std::string FactoryImports;
		for (const auto Module : Modules) FactoryImports += "import " + std::string(Module) + ";\n";
		OutSource = "module DurinGeneratedMaterial;\n" + FactoryImports;
		OutSource += R"(
import Material.SurfaceMaterial;
import Material.MeshUniforms;
import SceneData;
#include "Material/SurfacePassResources.slang"

#define DURIN_MATERIAL_DYNAMIC_VARYINGS )";
		for (uint32 Slot = 0; Slot < Interpolators.size(); ++Slot)
			OutSource += std::format("    {} interpolator{} : TEXCOORD{}; ",
				SlangType(Interpolators[Slot].Semantics.Type), Slot, Slot + 7);
		// Custom channels are flat varyings, so grouped fragments never read the
		// representative draw's primitive uniform for another visible instance.
		uint32 CustomLocation = 7 + static_cast<uint32>(Interpolators.size());
		std::string CopyCustomData = "void CopyPrimitiveCustomData(inout VSOutput input, MaterialPrimitiveUniform primitive)\n{\n";
		for (const auto [Kind, Name, UniformName] : {
			std::tuple{0u, "customPrimitiveData", "CustomPrimitiveData"},
			std::tuple{1u, "customInstanceData", "CustomInstanceData"}})
		{
			const auto& Slots = Evaluation.CustomDataSlots[Kind];
			for (uint32 Slot = 0; Slot < Slots.size(); ++Slot)
				if (Slots[Slot])
				{
					OutSource += std::format("    nointerpolation float4 {}{} : TEXCOORD{}; ", Name, Slot, CustomLocation++);
					CopyCustomData += std::format("    input.{}{} = primitive.{}[{}];\n", Name, Slot, UniformName, Slot);
				}
		}
		if (PixelNeedsPrimitiveData) OutSource += std::format("    nointerpolation uint sceneInstanceId : TEXCOORD{}; ", CustomLocation);
		OutSource += "\n#include \"Material/MaterialVertexOutput.slang\"\n#undef DURIN_MATERIAL_DYNAMIC_VARYINGS\n";
		OutSource += CopyCustomData + "}\n";
        const auto MaterialParameters = BuildMaterialBaseParameterSchema(Layout, Collections);
        if (!MaterialParameters) return std::unexpected(MaterialParameters.error());
        auto Declaration = [&](std::string_view Name) {
            const auto Field = std::ranges::find(MaterialParameters->Fields, Name, &FShaderParameterField::ShaderName);
            return Field == MaterialParameters->Fields.end() ? std::string{} : GenerateShaderParameterDeclaration(Field->ShaderType, Field->ShaderName);
        };
		OutSource += "struct MaterialUniform\n{\n    // Reserved header; view/pass controls are independent parameter owners.\n    float4 Reserved;\n";
		for (uint32 Index = 0; Index < Layout.UniformFieldCount; ++Index)
			OutSource += std::format("    float4 Value{};\n", Index);
		OutSource += "};\n";
		OutSource += Declaration("Material");
		OutSource += std::string("#define MATERIAL_PARAMETER(Owner, Name, Type, BindingType, Optional, Usage) Type Name;\n#include \"Material/ViewParameters.inl\"\n#undef MATERIAL_PARAMETER\n");
		for (const auto& Field : Layout.Fields)
		{
			if (Field.Storage != EMaterialRenderFieldStorage::Resource) continue;
			const auto Index = Field.CompactIndex;
			OutSource += Declaration(GetMaterialTextureParameterName(Index));
            OutSource += Declaration(GetMaterialSamplerParameterName(Index));
		}
		for (uint32 Index = 0; Index < Collections.size(); ++Index)
		{
			OutSource += std::format("struct MaterialCollectionUniform{}\n{{\n    float4 Reserved;\n", Index);
			for (uint32 Field = 0; Field < Collections[Index].UniformLayout.UniformFieldCount; ++Field)
				OutSource += std::format("    float4 Value{};\n", Field);
			OutSource += "};\n";
            OutSource += Declaration(GetMaterialCollectionParameterName(Index));
		}

		auto FindField = [&](const FMaterialFieldKey& Id) -> const FMaterialRenderField* {
			const auto It = std::ranges::find(Layout.Fields, Id, &FMaterialRenderField::ParameterId);
			return It == Layout.Fields.end() ? nullptr : &*It;
		};
		auto FindCollectionField = [&](FGuid CollectionId, FGuid ParameterId)
			-> std::pair<uint32, const FMaterialRenderField*> {
			for (uint32 Index = 0; Index < Collections.size(); ++Index)
				if (Collections[Index].CollectionId == CollectionId)
				{
					const auto Field = std::ranges::find(Collections[Index].UniformLayout.Fields,
						ParameterId, &FMaterialRenderField::ParameterId);
					return {Index, Field == Collections[Index].UniformLayout.Fields.end()
						? nullptr : &*Field};
				}
			return {0, nullptr};
		};
		OutSource += R"(
float2 SelectAuthoredUV(VSOutput input, float channel)
{
    uint index = (uint)clamp(floor(channel + 0.5), 0.0, 3.0);
    return index == 1u ? input.uv1 : (index == 2u ? input.uv2 : (index == 3u ? input.uv3 : input.uv0));
}
float3 MaterialSafeNormalize(float3 value)
{
    float lengthSquared = dot(value, value);
    return lengthSquared > 1.0e-12 ? value * rsqrt(lengthSquared) : float3(0.0);
}
float3x3 MaterialTangentToWorld(VSOutput input)
{
    float3 normal = MaterialSafeNormalize(input.worldNormal);
    float3 tangent = input.worldTangent.xyz - normal * dot(normal, input.worldTangent.xyz);
    tangent = MaterialSafeNormalize(tangent);
    float3 bitangent = input.worldTangent.w * MaterialSafeNormalize(cross(normal, tangent));
    return float3x3(tangent, bitangent, normal);
}
)";
		std::set<std::string_view> EmittedFunctions;
		for (const auto Stage : {EMaterialEvaluationStage::Vertex, EMaterialEvaluationStage::Pixel})
		{
			const bool bVertex = Stage == EMaterialEvaluationStage::Vertex;
			if (IR.Domain == EMaterialDomain::PostProcess && bVertex) continue;
			if (Entry && VertexEntry != bVertex) continue;
			const auto& EvaluationOrder = bVertex && !Entry ? Evaluation.VertexNodes : Plan.Nodes;
			for (const auto Index : EvaluationOrder)
			{
				const auto* Call = IR.GetValues()[Index].As<MIR::FShaderFunctionCall>();
				if (!Call || !EmittedFunctions.insert(Call->GetIdentity()).second) continue;
				const auto& Function = Call->GetDefinition();
				OutSource += std::format("{} MaterialFn_{}(", SlangType(Function.Result.Type), Call->GetIdentity());
				for (size_t I = 0; I < Function.Parameters.size(); ++I)
				{
					if (I) OutSource += ", ";
					OutSource += std::format("{} arg{}", SlangType(Function.Parameters[I]), I);
				}
				OutSource += ")\n{\n" + Function.Body + "\n}\n";
			}
			auto CustomOutputs = GetMaterialCustomOutputs() | std::views::filter([&](const auto& Family) {
				return std::ranges::any_of(Plan.CustomOutputRoots, [&](const auto& Root) {
					return std::ranges::contains(Family.Outputs, Root.AttributeID, &FMaterialCustomOutputSlot::Id);
				});
			});
			const bool EmitCustom = !bVertex && !CustomOutputs.empty();
			if (EmitCustom)
			{
				for (const auto& Family : CustomOutputs)
					OutSource += std::format("#define DURIN_NUM_{} {}\n", Family.FunctionName, Family.Outputs.size());
				OutSource += "struct FMaterialCustomOutputs\n{\n";
				for (const auto& Family : CustomOutputs)
					for (size_t Slot = 0; Slot < Family.Outputs.size(); ++Slot)
					{
						const auto Type = SlangType(Family.Outputs[Slot].Semantics.Type);
						OutSource += std::format("    {0} value_{1}{2};\n    {0} {1}{2}() {{ return value_{1}{2}; }}\n",
							Type, Family.FunctionName, Slot);
					}
				OutSource += "};\n";
			}
			OutSource += bVertex
				? "VSOutput EvaluateGeneratedVertex(VSOutput input, MaterialPrimitiveUniform MaterialPrimitive, out float3 offset)\n{\n"
				: !EmitCustom ? "FMaterialSurface EvaluateGeneratedMaterial(VSOutput input)\n{\n"
				: "FMaterialSurface EvaluateGeneratedMaterial(VSOutput input, out FMaterialCustomOutputs customOutputs)\n{\n";
			if (!bVertex && PixelNeedsPrimitiveData)
			{
				OutSource += "    MaterialPrimitiveUniform MaterialPrimitive = TranslateMaterialPrimitive(GetMaterialPrimitiveData(input.sceneInstanceId), MaterialView);\n";
			}
			std::vector<std::string> Expressions(IR.GetValues().size());
			uint32 LocalIndex = 0;
			for (const uint32 Index : EvaluationOrder)
			{
				const MIR::FValue& Node = IR.GetValues()[Index];
				auto Input = [&](size_t Slot) -> const std::string& {
					return Expressions[Node.GetUses()[Slot]];
				};
				std::string Expression;
				if (const auto* Call = Node.As<MIR::FShaderFunctionCall>())
				{
					Expression = std::format("MaterialFn_{}(", Call->GetIdentity());
					for (size_t I = 0; I < Node.GetUses().size(); ++I)
					{
						if (I) Expression += ", ";
						Expression += Input(I);
					}
					Expression += ")";
				}
				else if (const auto* Operator = Node.As<MIR::FOperator>())
				{
					const auto& Op = static_cast<const MIR::FArithmetic&>(Node);
					switch (Operator->Op)
					{
					case MIR::EOperator::Add: Expression = std::format("({} + {})", Expressions[Op.Left()], Expressions[Op.Right()]); break;
					case MIR::EOperator::Subtract: Expression = std::format("({} - {})", Expressions[Op.Left()], Expressions[Op.Right()]); break;
					case MIR::EOperator::Multiply: Expression = std::format("({} * {})", Expressions[Op.Left()], Expressions[Op.Right()]); break;
					case MIR::EOperator::Divide: Expression = std::format("({} / {})", Expressions[Op.Left()], Expressions[Op.Right()]); break;
					case MIR::EOperator::Minimum: Expression = std::format("min({}, {})", Expressions[Op.Left()], Expressions[Op.Right()]); break;
					case MIR::EOperator::Maximum: Expression = std::format("max({}, {})", Expressions[Op.Left()], Expressions[Op.Right()]); break;
					case MIR::EOperator::Negate: Expression = std::format("(-{})", Expressions[Op.Left()]); break;
					case MIR::EOperator::OneMinus: Expression = std::format("(1.0 - {})", Expressions[Op.Left()]); break;
					case MIR::EOperator::Absolute: Expression = std::format("abs({})", Expressions[Op.Left()]); break;
					case MIR::EOperator::Saturate: Expression = std::format("saturate({})", Expressions[Op.Left()]); break;
					case MIR::EOperator::Normalize: Expression = Node.ResultType == EMaterialProgramValueType::Float ? "1.0f" : Node.ResultType == EMaterialProgramValueType::Float3
						? std::format("MaterialSafeNormalize({})", Expressions[Op.Left()]) : std::format("normalize({})", Expressions[Op.Left()]); break;
					case MIR::EOperator::Clamp: Expression = std::format("clamp({}, {}, {})", Expressions[Op.Left()], Expressions[Op.Right()], Expressions[Op.Third()]); break;
					case MIR::EOperator::Lerp: Expression = std::format("lerp({}, {}, {})", Expressions[Op.Left()], Expressions[Op.Right()], Expressions[Op.Third()]); break;
					case MIR::EOperator::Sine: Expression = std::format("sin({})", Expressions[Op.Left()]); break;
					case MIR::EOperator::Cosine: Expression = std::format("cos({})", Expressions[Op.Left()]); break;
					case MIR::EOperator::Dot:
						Expression = IR.GetValues()[Op.Left()].ResultType == EMaterialProgramValueType::Float
							? std::format("({} * {})", Expressions[Op.Left()], Expressions[Op.Right()]) : std::format("dot({}, {})", Expressions[Op.Left()], Expressions[Op.Right()]);
						break;
					case MIR::EOperator::Cross: Expression = std::format("cross({}, {})", Expressions[Op.Left()], Expressions[Op.Right()]); break;
					case MIR::EOperator::Length:
						Expression = IR.GetValues()[Op.Left()].ResultType == EMaterialProgramValueType::Float
							? std::format("abs({})", Expressions[Op.Left()]) : std::format("length({})", Expressions[Op.Left()]);
						break;
					case MIR::EOperator::Distance:
						Expression = IR.GetValues()[Op.Left()].ResultType == EMaterialProgramValueType::Float
							? std::format("abs({} - {})", Expressions[Op.Left()], Expressions[Op.Right()]) : std::format("distance({}, {})", Expressions[Op.Left()], Expressions[Op.Right()]);
						break;
					case MIR::EOperator::Pow: Expression = std::format("select({0} <= 2.980233e-8f, 0.0f, pow({0}, {1}))", Expressions[Op.Left()], Expressions[Op.Right()]); break;
					case MIR::EOperator::Sqrt: Expression = std::format("sqrt({})", Expressions[Op.Left()]); break;
					case MIR::EOperator::Exp: Expression = std::format("exp({})", Expressions[Op.Left()]); break;
					case MIR::EOperator::Log: Expression = std::format("log({})", Expressions[Op.Left()]); break;
					case MIR::EOperator::Floor: Expression = std::format("floor({})", Expressions[Op.Left()]); break;
					case MIR::EOperator::Ceil: Expression = std::format("ceil({})", Expressions[Op.Left()]); break;
					case MIR::EOperator::Round: Expression = std::format("round({})", Expressions[Op.Left()]); break;
					case MIR::EOperator::Frac: Expression = std::format("frac({})", Expressions[Op.Left()]); break;
					case MIR::EOperator::Fmod: Expression = std::format("fmod({}, {})", Expressions[Op.Left()], Expressions[Op.Right()]); break;
					case MIR::EOperator::Step: Expression = std::format("step({}, {})", Expressions[Op.Left()], Expressions[Op.Right()]); break;
					case MIR::EOperator::SmoothStep: Expression = std::format("smoothstep({}, {}, {})", Expressions[Op.Left()], Expressions[Op.Right()], Expressions[Op.Third()]); break;
					case MIR::EOperator::Sign: Expression = std::format("sign({})", Expressions[Op.Left()]); break;
					case MIR::EOperator::Reflect: Expression = std::format("reflect({}, {})", Expressions[Op.Left()], Expressions[Op.Right()]); break;
					case MIR::EOperator::DecodeNormalRG: Expression = std::format("DecodeTextureNormal({})", Expressions[Op.Left()]); break;
					case MIR::EOperator::BlendNormalsRNM: Expression = std::format("BlendSurfaceNormalsRNM({}, {})", Expressions[Op.Left()], Expressions[Op.Right()]); break;
					}
				}
				else if (Node.As<MIR::FVertexInterpolator>())
				{
				const auto Slot = std::ranges::find(Interpolators, Index, &FLinkedMaterialEvaluation::FInterpolator::ReadNode) - Interpolators.begin();
					Expression = std::format("input.interpolator{}", Slot);
				}
				else if (const auto* External = Node.As<MIR::EExternal>())
				{
					switch (*External)
					{
					case MIR::EExternal::WorldPosition:
					{
						Expression = "input.worldPosition"; break;
					}
					case MIR::EExternal::Time:
					{
						Expression = "MaterialView.Parameters.x"; break;
					}
					case MIR::EExternal::CameraPosition:
					{
						Expression = "MaterialView.CameraWorldPosition.xyz"; break;
					}
					case MIR::EExternal::CameraVector:
					{
						Expression = "MaterialSafeNormalize(MaterialView.CameraWorldPosition.xyz - input.worldPosition)"; break;
					}
					case MIR::EExternal::ObjectPosition:
					{
						Expression = "MaterialPrimitive.BoundsCenter.xyz"; break;
					}
					case MIR::EExternal::VertexNormal:
					{
						Expression = "MaterialSafeNormalize(input.worldNormal)"; break;
					}
					case MIR::EExternal::ScreenPosition:
					{
						Expression = "(input.pos.xy - MaterialView.Viewport.xy) * MaterialView.ReciprocalViewport.xy"; break;
					}
					case MIR::EExternal::ViewSize:
					{
						Expression = "MaterialView.Viewport.zw"; break;
					}
					case MIR::EExternal::UVChannel:
					{
						Expression = std::format("SelectAuthoredUV(input, {})", Expressions[static_cast<const MIR::TUnary<MIR::EExternal>&>(Node).Source()]); break;
					}
					case MIR::EExternal::VertexColor: Expression = "input.color"; break;
					case MIR::EExternal::ViewOriginHigh: Expression = "MaterialView.WorldOriginHigh.xyz"; break;
					case MIR::EExternal::ViewOriginLow: Expression = "MaterialView.WorldOriginLow.xyz"; break;
					}
				}
				else if (const auto* CustomRead = Node.As<MIR::FCustomDataRead>())
				{
					const uint32 First = CustomRead->Index;
					const auto Name = CustomRead->Op == MIR::ECustomData::PrimitiveCustomData
						? "customPrimitiveData" : "customInstanceData";
					Expression = std::string(SlangType(Node.ResultType)) + "(";
					for (uint32 Component = 0; Component <= static_cast<uint32>(Node.ResultType); ++Component)
					{
						if (Component) Expression += ", ";
						Expression += std::format("input.{}{}[{}]", Name, (First + Component) / 4, (First + Component) % 4);
					}
					Expression += ")";
				}
				else if (const auto* SceneRead = Node.As<MIR::FSceneTextureRead>())
				{
					const auto& Coordinates = Expressions[static_cast<const MIR::TUnary<MIR::FSceneTextureRead>&>(Node).Source()];
					switch (SceneRead->Op)
					{
					case MIR::ESceneTexture::SceneTexture:
					{
						const auto GBuffer = [&] {
							const auto Source = MaterialSceneTextures[size_t(SceneRead->SceneTextureId)].GBuffer;
							return std::format("ReadMaterialGBuffer({0}, {1}, {2})", Coordinates,
								Source == EMaterialGBufferRead::Material ? std::format("ReadGBufferMaterial({})", Coordinates) : "float4(0)",
								Source == EMaterialGBufferRead::Normals ? std::format("ReadGBufferNormals({})", Coordinates) : "float4(0)");
						};
						switch (SceneRead->SceneTextureId)
						{
						case EMaterialSceneTextureId::PostProcessInput0:
						case EMaterialSceneTextureId::PostProcessInput2:
						case EMaterialSceneTextureId::PostProcessInput3:
							Expression = std::format("ReadMaterialInput{}{}({})",
								SceneRead->SceneTextureId == EMaterialSceneTextureId::PostProcessInput0 ? 0
									: SceneRead->SceneTextureId == EMaterialSceneTextureId::PostProcessInput2 ? 2 : 3,
								SceneRead->Filter == EMaterialSceneTextureFilter::Linear ? "Linear" : "Point", Coordinates);
							break;
						case EMaterialSceneTextureId::DeviceDepth:
							Expression = std::format("ReadMaterialDeviceDepth({}).xxxx", Coordinates);
							break;
						case EMaterialSceneTextureId::SceneDepth:
							Expression = std::format("ReadMaterialSceneDepth({}).yyyy", Coordinates);
							break;
						case EMaterialSceneTextureId::BaseColor: Expression = "float4(" + GBuffer() + ".baseColor, 0)"; break;
						case EMaterialSceneTextureId::MaterialAO: Expression = GBuffer() + ".ambientOcclusion.xxxx"; break;
						case EMaterialSceneTextureId::Metallic: Expression = GBuffer() + ".metallic.xxxx"; break;
						case EMaterialSceneTextureId::Specular: Expression = GBuffer() + ".specular.xxxx"; break;
						case EMaterialSceneTextureId::Roughness: Expression = GBuffer() + ".roughness.xxxx"; break;
						case EMaterialSceneTextureId::WorldNormal: Expression = "float4(" + GBuffer() + ".shadingNormal, 0)"; break;
						case EMaterialSceneTextureId::GeometricNormal: Expression = "float4(" + GBuffer() + ".geometricNormal, 0)"; break;
						case EMaterialSceneTextureId::ShadingModelID:
							Expression = "float4(" + GBuffer() + ".flags & GBufferLitModelMask, 0, 0, 0)";
							break;
						case EMaterialSceneTextureId::AmbientOcclusion:
							Expression = std::format("ReadMaterialAmbientOcclusion({}).xxxx", Coordinates);
							break;
						}
						break;
					}
					case MIR::ESceneTexture::SceneDepth:
					{
						Expression = std::format("ReadMaterialSceneDepth({})", Coordinates); break;
					}
					}
				}
				else if (const auto* TransformInstruction = Node.As<MIR::FTransform>())
				{
					const auto& Transform = TransformInstruction->Spaces;
					const auto& Value = Expressions[static_cast<const MIR::TUnary<MIR::FTransform>&>(Node).Source()];
					auto ToWorldDirection = [&](std::string_view InputValue) -> std::string {
						switch (Transform.Source)
						{
						case EMaterialCoordinateSpace::Object: return std::format("mul(MaterialPrimitive.LocalToWorld, float4({}, 0.0)).xyz", InputValue);
						case EMaterialCoordinateSpace::World: return std::string(InputValue);
						case EMaterialCoordinateSpace::View: return std::format("mul(MaterialView.ViewToWorld, float4({}, 0.0)).xyz", InputValue);
						case EMaterialCoordinateSpace::Tangent: return std::format("mul({}, MaterialTangentToWorld(input))", InputValue);
						default: return {};
						}
					};
					auto FromWorldDirection = [&](std::string_view InputValue) -> std::string {
						switch (Transform.Destination)
						{
						case EMaterialCoordinateSpace::Object: return std::format("mul(MaterialPrimitive.WorldToLocal, float4({}, 0.0)).xyz", InputValue);
						case EMaterialCoordinateSpace::World: return std::string(InputValue);
						case EMaterialCoordinateSpace::View: return std::format("mul(MaterialView.WorldToView, float4({}, 0.0)).xyz", InputValue);
						case EMaterialCoordinateSpace::Tangent: return std::format("mul(MaterialTangentToWorld(input), {})", InputValue);
						default: return {};
						}
					};
					if (TransformInstruction->Op == MIR::ETransform::TransformPosition)
					{
						std::string World = Transform.Source == EMaterialCoordinateSpace::Object
							? std::format("mul(MaterialPrimitive.LocalToWorld, float4({}, 1.0)).xyz", Value)
							: Transform.Source == EMaterialCoordinateSpace::View
								? std::format("mul(MaterialView.ViewToWorld, float4({}, 1.0)).xyz", Value) : Value;
						Expression = Transform.Destination == EMaterialCoordinateSpace::Object
							? std::format("mul(MaterialPrimitive.WorldToLocal, float4({}, 1.0)).xyz", World)
							: Transform.Destination == EMaterialCoordinateSpace::View
								? std::format("mul(MaterialView.WorldToView, float4({}, 1.0)).xyz", World) : World;
					}
					else if (TransformInstruction->Op == MIR::ETransform::TransformDirection)
						Expression = FromWorldDirection(ToWorldDirection(Value));
					else
					{
						auto ToWorldNormal = [&](std::string_view InputValue) -> std::string {
							switch (Transform.Source)
							{
							case EMaterialCoordinateSpace::Object: return std::format("mul(MaterialPrimitive.NormalToWorld, float4({}, 0.0)).xyz", InputValue);
							case EMaterialCoordinateSpace::World: return std::string(InputValue);
							case EMaterialCoordinateSpace::View: return std::format("mul(transpose((float3x3)MaterialView.WorldToView), {})", InputValue);
							case EMaterialCoordinateSpace::Tangent: return std::format("mul({}, MaterialTangentToWorld(input))", InputValue);
							default: return {};
							}
						};
						auto FromWorldNormal = [&](std::string_view InputValue) -> std::string {
							switch (Transform.Destination)
							{
							case EMaterialCoordinateSpace::Object: return std::format("mul(transpose((float3x3)MaterialPrimitive.LocalToWorld), {})", InputValue);
							case EMaterialCoordinateSpace::World: return std::string(InputValue);
							case EMaterialCoordinateSpace::View: return std::format("mul(transpose((float3x3)MaterialView.ViewToWorld), {})", InputValue);
							case EMaterialCoordinateSpace::Tangent: return std::format("mul(MaterialTangentToWorld(input), {})", InputValue);
							default: return {};
							}
						};
						Expression = std::format("MaterialSafeNormalize({})", FromWorldNormal(ToWorldNormal(Value)));
					}
				}
				else if (const auto* Constant = Node.As<MIR::FConstant>())
				{
					Expression = LiteralExpression(Node.ResultType, Constant->Literal);
				}
				else if (const auto* Parameter = Node.As<MIR::FParameter>())
				{
					switch (Parameter->Op)
					{
					case MIR::EParameter::Parameter:
					{
						if (const auto* Field = FindField(FMaterialFieldKey(Node.Get<MIR::FParameter>().Name)))
						{
							constexpr std::array<std::string_view, 4> Swizzles{".x", ".xy", ".xyz", ""};
							Expression = std::format("Material.Value{}{}", Field->CompactIndex,
								Swizzles[static_cast<size_t>(Node.ResultType)]);
						}
						break;
					}
					case MIR::EParameter::TextureParameter:
					{
						if (const auto* Field = FindField(FMaterialFieldKey(Node.Get<MIR::FParameter>().Name)))
							Expression = std::format("MaterialTexture{}", Field->CompactIndex);
						break;
					}
					}
				}
				else if (const auto* Collection = Node.As<MIR::FCollectionParameter>())
				{
					const auto& Reference = *Collection;
					const auto [CollectionIndex, Field] = FindCollectionField(
						Reference.CollectionId, Reference.ParameterId);
					if (Field)
					{
						constexpr std::array<std::string_view, 4> Swizzles{
							".x", ".xy", ".xyz", ""};
						Expression = std::format("MaterialCollection{}.Value{}{}",
							CollectionIndex, Field->CompactIndex,
							Swizzles[static_cast<size_t>(Node.ResultType)]);
					}
				}
				else if (const auto* TextureRead = Node.As<MIR::FTextureRead>())
				{
					const auto& Sample = static_cast<const MIR::FSample&>(Node);
					const auto& TextureNode = IR.GetValues()[Sample.Resource()];
					if (const auto* Field = FindField(FMaterialFieldKey(TextureNode.Get<MIR::FParameter>().Name)))
					{
						const auto Mode = TextureRead->Mode;
						const auto Method = Mode == EMaterialTextureReadMode::Level ? "SampleLevel"
							: Mode == EMaterialTextureReadMode::Bias ? "SampleBias"
							: Mode == EMaterialTextureReadMode::Grad ? "SampleGrad" : "Sample";
						const auto Coordinates = TextureRead->Op == MIR::ETexture::TextureSampleCube
							? std::format("((all(isfinite({0})) && dot({0}, {0}) > 0.0) ? {0} : float3(1,0,0))", Expressions[Sample.Coordinates()]) : Expressions[Sample.Coordinates()];
						Expression = std::format("{}.{}(MaterialSampler{}, {}", Expressions[Sample.Resource()], Method, Field->CompactIndex, Coordinates);
						if (Mode == EMaterialTextureReadMode::Grad)
							Expression += ", " + Expressions[Sample.Ddx()] + ", " + Expressions[Sample.Ddy()];
						else if (Mode != EMaterialTextureReadMode::Implicit) Expression += ", " + Expressions[Sample.Mip()];
						Expression += ")";
					}
				}
				else if (const auto* Composite = Node.As<MIR::EComposite>())
				{
					switch (*Composite)
					{
					case MIR::EComposite::MakeFloat2:
					case MIR::EComposite::MakeFloat3:
					case MIR::EComposite::MakeFloat4:
					{
						Expression = std::format("{}(", SlangType(Node.ResultType));
						for (size_t Slot = 0; Slot < Node.GetUses().size(); ++Slot)
						{
							if (Slot) Expression += ", ";
							Expression += Input(Slot);
						}
						Expression += ")"; break;
					}
					case MIR::EComposite::Splat2:
					case MIR::EComposite::Splat3:
					case MIR::EComposite::Splat4:
					{
						Expression = std::format("{}({})", SlangType(Node.ResultType), Input(0)); break;
					}
					}
				}
				else if (const auto* Mask = Node.As<MIR::FSwizzle>())
				{
					constexpr std::string_view Components = "xyzw";
					Expression = Expressions[static_cast<const MIR::TUnary<MIR::FSwizzle>&>(Node).Source()] + ".";
					for (uint8 Slot = 0; Slot < Mask->Length; ++Slot)
						Expression += Components[Mask->Components[Slot]];
				}
				if (Expression.empty())
				{
					OutSource.clear();
					return std::unexpected(std::format("Material IR node cannot be generated. [index {}]", Index));
				}
				const auto SymbolIndex = bVertex ? LocalIndex++ : Index;
				Expressions[Index] = std::format("n{}", SymbolIndex);
				if (Node.ResultType != EMaterialProgramValueType::Texture2D && Node.ResultType != EMaterialProgramValueType::TextureCube)
					OutSource += std::format("    {} n{} = {};\n",
						SlangType(Node.ResultType), SymbolIndex, Expression);
				else
					Expressions[Index] = std::move(Expression);
			}
			if (bVertex)
			{
				for (uint32 Slot = 0; Slot < Interpolators.size(); ++Slot)
					OutSource += std::format("    input.interpolator{} = {};\n", Slot,
						Expressions[Interpolators[Slot].VertexValue]);
				const auto Offset = GetRoot(EMaterialProperty::MP_WorldPositionOffset);
				OutSource += std::format("    offset = {};\n    input.worldPosition += offset;\n    return input;\n}}\n",
					Offset.bExpression ? Expressions[Offset.ExpressionIndex] : LiteralExpression(Offset.Type, Offset.Literal));
			}
			else
			{
				using P = EMaterialProperty;
				const std::array Fields{
					std::pair{P::MP_BaseColor, "baseColor"}, std::pair{P::MP_Normal, "tangentNormal"},
					std::pair{P::MP_Metallic, "metallic"}, std::pair{P::MP_Roughness, "roughness"},
					std::pair{P::MP_AmbientOcclusion, "ambientOcclusion"}, std::pair{P::MP_EmissiveColor, "emissive"},
					std::pair{P::MP_Opacity, "opacity"}, std::pair{P::MP_OpacityMask, "opacityMask"},
					std::pair{P::MP_Specular, "specular"}, std::pair{P::MP_ClearCoat, "clearCoat"},
					std::pair{P::MP_ClearCoatRoughness, "clearCoatRoughness"},
					std::pair{P::MP_Refraction, "refraction"}
				};
				OutSource += "    FMaterialSurface result;\n";
				for (const auto& [Property, Field] : Fields)
				{
					const auto Root = GetRoot(Property);
					if (Root.bExpression && Root.ExpressionIndex >= Expressions.size())
						return std::unexpected("Per-property Surface Root expression is out of bounds.");
					const auto Value = Root.bExpression ? Expressions[Root.ExpressionIndex] : LiteralExpression(Root.Type, Root.Literal);
					OutSource += std::format("    result.{} = {};\n", Field, Value);
				}
				for (const auto& Family : CustomOutputs)
					for (size_t Slot = 0; Slot < Family.Outputs.size(); ++Slot)
					{
						const auto& Field = Family.Outputs[Slot];
					const auto It = std::ranges::find(Plan.CustomOutputRoots, Field.Id, &MIR::FModule::FAttributeRoot::AttributeID);
					const auto Value = It == Plan.CustomOutputRoots.end() ? LiteralExpression(Field.Semantics.Type, Field.DefaultValue)
							: It->bExpression ? Expressions.at(It->ExpressionIndex) : LiteralExpression(It->Type, It->Literal);
						OutSource += std::format("    customOutputs.value_{}{} = {};\n", Family.FunctionName, Slot, Value);
					}
				OutSource += "#if DURIN_MATERIAL_SHADING_MODEL != 2\n    result.clearCoat = 0.0;\n#endif\n";
				OutSource += IR.Domain == EMaterialDomain::PostProcess ? "    return result;\n}\n" : "    return EvaluateMaterialSurface(result);\n}\n";
				if (EmitCustom) OutSource += "FMaterialSurface EvaluateGeneratedMaterial(VSOutput input)\n{\n"
					"    FMaterialCustomOutputs unused;\n    return EvaluateGeneratedMaterial(input, unused);\n}\n";
			}
		} // Stage-specific expression closures.
		if (IR.Domain == EMaterialDomain::PostProcess) OutSource += "#define DURIN_GENERATED_MATERIAL_POSTPROCESS 1\n";
		else OutSource += std::format("#define DURIN_MATERIAL_AUTHORED_SPECULAR {}\n#define DURIN_GENERATED_MATERIAL 1\n#define DURIN_MATERIAL_VERTEX_STAGE {}\n#define DURIN_MATERIAL_PIXEL_STAGE {}\n#define DURIN_MATERIAL_PIXEL_PRIMITIVE_DATA {}\n#include \"Material/SurfacePasses.slang\"\n",
			UsesAuthoredSpecular(IR, GetRoot(EMaterialProperty::MP_Specular)) ? 1 : 0, !Entry || VertexEntry ? 1 : 0,
			!VertexEntry ? 1 : 0, PixelNeedsPrimitiveData ? 1 : 0);
		for (const auto Source : PassSources) OutSource += std::format("#include \"{}.slang\"\n", Source);
		if (!VertexIncludes.empty())
		{
			OutSource += "#include \"VertexFactory/MaterialVertexEvaluation.slang\"\n";
			for (const auto Include : VertexIncludes) OutSource += std::format("#include \"{}\"\n", Include);
		}
		if (OutSource.size() > MaterialProgramMaxSourceBytes)
		{
			OutSource.clear();
			return std::unexpected("Generated material Slang exceeds the supported byte bound.");
		}
		return {};
	}

	auto GenerateMaterialProgramSlang(const MIR::FModule& IR) -> FMaterialSourceGenerationResult
	{
		std::vector<FMaterialCompilerParameterDeclaration> Parameters;
		for (const auto& Node : IR.GetValues().View())
		{
			if (!MIR::Matches(Node.GetOperation(), MIR::EParameter::Parameter)
				&& !MIR::Matches(Node.GetOperation(), MIR::EParameter::TextureParameter)) continue;
			EMaterialParameterType Type = EMaterialParameterType::Texture;
			switch (Node.ResultType)
			{
			case EMaterialProgramValueType::Float: Type = EMaterialParameterType::Scalar; break;
			case EMaterialProgramValueType::Float2: Type = EMaterialParameterType::Vector2; break;
			case EMaterialProgramValueType::Float3: Type = EMaterialParameterType::Vector; break;
			case EMaterialProgramValueType::Float4: Type = EMaterialParameterType::Vector4; break;
			default: break;
			}
			const FMaterialCompilerParameterDeclaration Parameter{FMaterialFieldKey(Node.Get<MIR::FParameter>().Name), Type};
			if (!std::ranges::contains(Parameters, Parameter)) Parameters.push_back(Parameter);
		}
		const auto Layout = CompileMaterialLayout(Parameters);
		if (!Layout) return {.Diagnostics = {{.Message = std::format("{}{} [index {}]", GetMaterialLayoutErrorText(Layout.Validation.Error), Layout.Validation.ParameterId.IsValid() ? std::format(" [parameter {}]", Layout.Validation.ParameterId.ToString()) : "", Layout.Validation.FieldIndex)}}};
		return GenerateMaterialProgramSlang(IR, Layout.Layout);
	}

	auto GenerateMaterialProgramSlang(const MIR::FModule& IR, const FMaterialRenderLayout& Layout)
		-> FMaterialSourceGenerationResult
	{
		return GenerateMaterialProgramSlang(IR, Layout, {});
	}

	static auto GenerateWholeMaterialSlang(const MIR::FModule& IR,
		const FMaterialRenderLayout& Layout,
		std::span<const FMaterialParameterCollectionLayout> Collections,
		const FMaterialShaderEntrySet* Selected = nullptr)
		-> FMaterialSourceGenerationResult
	{
		FMaterialSourceGenerationResult Result;
		const auto Error = GenerateMaterialProgramSlangImpl(
			IR, Layout, Collections, Result.Source, LinkMaterialEvaluation(IR, Layout, nullptr), nullptr, Selected);
		Result.bSucceeded = static_cast<bool>(Error);
		if (!Error)
		{
			Result.Source.clear();
			Result.Diagnostics.push_back(MakeDiagnostic(Error.error()));
		}
		return Result;
	}

	auto GenerateMaterialProgramSlang(const MIR::FModule& IR,
		const FMaterialRenderLayout& Layout, std::span<const FMaterialParameterCollectionLayout> Collections)
		-> FMaterialSourceGenerationResult
	{
		auto Validation = MIR::Validate(IR, Layout);
		if (!Validation) return {.Diagnostics = std::move(Validation.Diagnostics)};
		return GenerateWholeMaterialSlang(IR, Layout, Collections);
	}

	auto GenerateMaterialProgramSlang(const FMaterialShaderMap& Map) -> FMaterialSourceGenerationResult
	{
		if (!Map.TranslationData)
			return {.Diagnostics = {MakeDiagnostic("Whole-material source requires an authored translation.")}};
		const auto& IR = Map.TranslationData->IR;
		const auto& Uniforms = Map.GetUniformExpressionSet();
		auto Validation = MIR::Validate(IR, Uniforms.ActiveParameters);
		if (!Validation) return {.Diagnostics = std::move(Validation.Diagnostics)};
		return GenerateWholeMaterialSlang(IR, Uniforms.Layout, Uniforms.CollectionLayouts, &Map.RequiredEntries);
	}

	auto ValidateMaterialShaderMap(const FMaterialShaderMap& Artifact) -> FMaterialLayoutValidationResult
	{
		if (!Artifact.ShaderMapId.IsValid() || Artifact.PassContractVersion != MaterialProgramFormatVersion)
			return {.Error = EMaterialLayoutError::InvalidIdentity};
		const auto Expected = CompileMaterialLayout(Artifact.GetUniformExpressionSet().ActiveParameters);
		if (!Expected) return Expected.Validation;
		if (Expected.Layout != Artifact.GetUniformExpressionSet().Layout) return {.Error = EMaterialLayoutError::InvalidField};
		const auto OutputContract = ValidateMaterialCompilationOutput(Artifact.GetCompilationOutput(), Artifact.Target, Artifact.CompiledShaders);
		if (!OutputContract) return OutputContract;
		auto OrderedEntries = Artifact.RequiredEntries;
		std::ranges::sort(OrderedEntries);
		return ValidateMaterialStageSequence(Artifact.CompiledShaders, OrderedEntries);
	}

	static auto CheckMaterialStageSequence(const auto& Stages,
		const FMaterialShaderEntrySet& OrderedEntries)
		-> FMaterialLayoutValidationResult
	{
		const auto Rejected = FMaterialLayoutValidationResult{.Error = EMaterialLayoutError::InvalidReflection};
		if (OrderedEntries.empty() || Stages.size() != OrderedEntries.size()) return Rejected;
		if (std::ranges::adjacent_find(OrderedEntries) != OrderedEntries.end()) return Rejected;
		for (const auto& Entry : OrderedEntries) if (!FindMaterialShaderEntry(Entry.ShaderType)) return Rejected;
		if (!std::ranges::any_of(OrderedEntries, [](const auto& E) { return FindMaterialShaderEntry(E.ShaderType)->Domain == EMaterialDomain::PostProcess; }) && (!std::ranges::any_of(OrderedEntries, [](auto E) { return FindMaterialShaderEntry(E.ShaderType)->Frequency == EShaderFrequency::Vertex; })
			|| !std::ranges::any_of(OrderedEntries, [](auto E) { return FindMaterialShaderEntry(E.ShaderType)->Frequency == EShaderFrequency::Fragment; }))) return Rejected;
		for (size_t Index = 0; Index < OrderedEntries.size(); ++Index)
		{
			const auto& Entry = *FindMaterialShaderEntry(OrderedEntries[Index].ShaderType);
			const auto& Product = Stages[Index];
			if (Product.Variant != OrderedEntries[Index]) return Rejected;
			if (!Product.Stage || Product.Stage->SourceEntryPoint != Entry.Name
				|| Product.Stage->Frequency != Entry.Frequency)
				return {.Error = EMaterialLayoutError::InvalidReflection, .FieldIndex = static_cast<uint32>(Index)};
		}
		return {};
	}

	static auto CheckMaterialCompiledStages(const auto& Stages,
		const FMaterialRenderLayout& Layout, const FMaterialCompilerResourceLimits& Limits,
		std::span<const FMaterialParameterCollectionLayout> Collections, const FMaterialShaderEntrySet& RequiredEntries)
		-> FMaterialLayoutValidationResult
	{
		auto Entries = RequiredEntries;
		std::ranges::sort(Entries);
		if (auto Valid = ValidateCompiledMaterialLayout(Layout, Limits); !Valid) return Valid;
		if (auto Sequence = CheckMaterialStageSequence(Stages, Entries); !Sequence) return Sequence;
		for (size_t Index = 0; Index < Entries.size(); ++Index)
		{
			const auto& Entry = *FindMaterialShaderEntry(Entries[Index].ShaderType);
			if (!ValidateMaterialShaderBindings(Stages[Index].Stage->Reflection, Entry.ShaderType, Entry.Frequency, Layout, Collections))
				return {.Error = EMaterialLayoutError::InvalidReflection, .FieldIndex = static_cast<uint32>(Index)};
		}
		return {};
	}

	auto ValidateMaterialStageSequence(std::span<const FMaterialCompiledShader> Stages,
		const FMaterialShaderEntrySet& OrderedEntries)
		-> FMaterialLayoutValidationResult
	{ return CheckMaterialStageSequence(Stages, OrderedEntries); }

	auto ValidateMaterialCompiledStages(std::span<const FMaterialCompiledShader> Stages,
		const FMaterialRenderLayout& Layout, const FMaterialCompilerResourceLimits& Limits,
		std::span<const FMaterialParameterCollectionLayout> Collections, const FMaterialShaderEntrySet& RequiredEntries)
		-> FMaterialLayoutValidationResult
	{ return CheckMaterialCompiledStages(Stages, Layout, Limits, Collections, RequiredEntries); }

	// Both inspection and compilation project one linked entry with its frozen environment.
	struct FMaterialIRToSlangTranslation
	{
		const FMaterialTranslatedProgram& Translation;
		const FMaterialShaderEntryRequest& Contract;

		auto Generate() const -> std::expected<FGeneratedShaderCompileRequest, std::string>;
		auto HashStageInput(const FGeneratedShaderCompileRequest& Request) const -> FXxHash128;
	};

	auto FMaterialIRToSlangTranslation::Generate() const -> std::expected<FGeneratedShaderCompileRequest, std::string>
	{
		if (!Translation.TranslationData) return std::unexpected("Material translation is unavailable.");
		const auto Variant = Contract.GetVariant();
		const auto& Resolved = Translation.Selection->Entries.at(Variant);
		FGeneratedShaderCompileRequest Request;
		Request.Target = Translation.Target;
		Request.AllowedImportVirtualPrefixes = {"/Engine/"};

		Request.MaximumOutputBytes = 8ull * 1024 * 1024;
		const auto& ManifestOptions = Translation.Selection->ManifestOptions;
		for (const auto& Dependency : Translation.Dependencies)
		{
			if (!Resolved.UsesSource(Dependency.VirtualPath)) continue;
			const bool IsMaterialEnvironment = Dependency.VirtualPath == MaterialEnvironmentPath;
			FShaderSourceTreeDescription Tree;
			Tree.VirtualPath = Dependency.VirtualPath;
			Tree.ContentHash = Dependency.ContentHash;
			Tree.EntryPoints = ManifestOptions.EntryPoints;
			Tree.Frequencies = ManifestOptions.Frequencies;
			Tree.Macros = ManifestOptions.Macros;
			Tree.bCompleteClosure = true;
			if (IsMaterialEnvironment) Request.ExpectedSourceTree = std::move(Tree);
			else Request.AdditionalSourceTrees.push_back(std::move(Tree));
		}
		if (const auto Generated = GenerateMaterialProgramSlangImpl(Translation.TranslationData->IR,
			Translation.UniformExpressionSet.Layout, Translation.UniformExpressionSet.CollectionLayouts, Request.Source,
			Translation.TranslationData->Evaluation, &Variant, nullptr, &Resolved); !Generated)
			return std::unexpected(Generated.error());
		Request.VirtualPath = "/Generated/MaterialStages/" + FXxHash128::HashBuffer(Request.Source).ToString();
		Request.EntryPoints = {Contract.Shader.EntryPoint}; Request.Frequencies = {Contract.Shader.Frequency};
		auto Schema = BuildMaterialParameterSchema(Contract.Shader.ShaderType, Translation.UniformExpressionSet.Layout,
			Translation.UniformExpressionSet.CollectionLayouts);
		if (!Schema) return std::unexpected(Schema.error());
		for (const auto& Field : Schema->Fields)
			if (Field.StaticUniform.Slot != ERHIUniformBufferStaticSlot::Count)
				Request.StaticUniforms.emplace(Field.ShaderName, Field.StaticUniform);
		Request.Macros = Resolved.Macros;
		Request.Macros.emplace_back("DURIN_PARAMETER_SCHEMA", std::format("\"{}\"", Contract.ParameterSchemaIdentity.ToString()));
		if (!std::ranges::any_of(Request.Macros, [](const auto& M) { return M.Name == "DURIN_STAGE_PARAMETER_SPACES"; }))
			Request.Macros.emplace_back("DURIN_STAGE_PARAMETER_SPACES", "1");
		return Request;
	}

	auto FMaterialIRToSlangTranslation::HashStageInput(const FGeneratedShaderCompileRequest& Request) const -> FXxHash128
	{
		FXxHash128Builder Hash;
		UpdateCanonicalHashString(Hash, Translation.CompilerIdentity);
		UpdateCanonicalHashString(Hash, GetMaterialTargetLabel(Translation.Target));
		UpdateCanonicalHash(Hash, Translation.PassContractVersion);
		UpdateCanonicalHashString(Hash, Request.VirtualPath); // Content-addressed projected source.
		UpdateCanonicalHashString(Hash, Contract.Shader.ShaderType);
		UpdateCanonicalHashString(Hash, Contract.Shader.EntryPoint);
		UpdateCanonicalHash(Hash, Contract.Shader.PermutationId);
		UpdateCanonicalHash(Hash, Contract.Shader.Frequency);
		UpdateCanonicalHash(Hash, uint64(Request.Macros.size()));
		for (const auto& Macro : Request.Macros)
		{
			UpdateCanonicalHashString(Hash, Macro.Name);
			UpdateCanonicalHash(Hash, Macro.HasValue());
			if (Macro.Value) UpdateCanonicalHashString(Hash, *Macro.Value);
		}
		const auto AddTree = [&](const FShaderSourceTreeDescription& Tree) {
			UpdateCanonicalHashString(Hash, Tree.VirtualPath);
			UpdateCanonicalHash(Hash, Tree.ContentHash);
		};
		if (Request.ExpectedSourceTree) AddTree(*Request.ExpectedSourceTree);
		for (const auto& Tree : Request.AdditionalSourceTrees) AddTree(Tree);
		return Hash.Finalize();
	}

	auto MakeMaterialShaderStageRequests(const FMaterialTranslatedProgram& Translation) -> std::vector<FGeneratedShaderCompileRequest>
	{
		std::vector<FGeneratedShaderCompileRequest> Requests;
		if (!Translation) return Requests;
		for (const auto& Contract : Translation.Entries)
		{
			auto Request = FMaterialIRToSlangTranslation{Translation, Contract}.Generate();
			if (!Request) return {};
			Requests.push_back(std::move(*Request));
		}
		return Requests;
	}

	auto PrepareMaterialShaderJobs(FMaterialTranslatedProgram& Translation,
		const FMaterialShaderMap* Previous) -> std::expected<std::vector<FShaderCompileJob>, std::string>
	{
		std::vector<FShaderCompileJob> Jobs;
		for (const auto& Contract : Translation.Entries)
		{
			const auto Variant = Contract.GetVariant();
			const auto Product = std::ranges::find(Translation.CompiledShaders, Variant, &FMaterialCompiledShader::Variant);
			if (Product == Translation.CompiledShaders.end()) return std::unexpected("Missing material shader entry: " + Variant.ShaderType);
			const auto* Prior = Previous ? Previous->FindCompiledShader(Variant) : nullptr;
			if (Prior && Translation.TranslationData && Translation.TranslationData == Previous->TranslationData
				&& Product->DependencyHash == Prior->DependencyHash && !Prior->InputHash.IsZero())
			{
				*Product = *Prior;
				continue;
			}
			const FMaterialIRToSlangTranslation Translator{Translation, Contract};
			auto Request = Translator.Generate();
			if (!Request) return std::unexpected("Failed to generate material shader entry: " + Variant.ShaderType + ". " + Request.error());
			Product->InputHash = Translator.HashStageInput(*Request);
			if (Prior && Prior->InputHash == Product->InputHash)
				Product->Stage = Prior->Stage;
			else
				Jobs.push_back({std::move(*Request), &*Product});
		}
		return Jobs;
	}
}
