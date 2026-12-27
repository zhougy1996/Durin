#include "Materials/MaterialBindingSchema.h"
#include "MaterialIRBuilder.h"
#include "Shader/MaterialShader.h"
#include "ShaderCore.h"
#include "MaterialTranslatedProgram.h"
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
			if (!Root.bExpression) return Root.Literal.X != .5f;
			return !IR.GetValues()[Root.ExpressionIndex].As<MIR::FConstant>()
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

	static auto GenerateMaterialProgramSlangImpl(const MIR::FModule& IR,
		const FMaterialRenderLayout& Layout,
		std::span<const FMaterialParameterCollectionLayout> Collections,
		std::string& OutSource, const FLinkedMaterialEvaluation& Evaluation, const FMaterialShaderVariant* Variant = nullptr,
		const FMaterialShaderMapLayout::FEntry* Resolved = nullptr) -> std::expected<void, std::string>
	{
		const auto* Entry = Resolved ? Resolved->Descriptor : nullptr;
		OutSource.clear();
		const bool VertexEntry = Entry && Entry->Frequency == EShaderFrequency::Vertex;
		const auto& Plan = Entry ? Evaluation.Entries.at(*Variant) : Evaluation.WholePixel;
		const bool PixelNeedsPrimitiveData = !Entry || VertexEntry
			? Evaluation.bVertexSuppliesSceneInstanceId : Plan.Requirements.Context.bMaterialPrimitive;
		const auto& Interpolators = Evaluation.Interpolators;
		const auto GetRoot = [&](EMaterialProperty Property) -> MIR::FModule::FAttributeRoot {
			const auto& Definition = *FMaterialAttributeDefinitionMap::Find(Property);
			const auto Root = std::ranges::find(Plan.AttributeRoots, Definition.AttributeID, &MIR::FModule::FAttributeRoot::AttributeID);
			if (Root != Plan.AttributeRoots.end()) return *Root;
			return {.AttributeID = Definition.AttributeID, .Type = Definition.Semantics.Type,
				.LegalStages = Definition.Semantics.Stages, .Literal = Definition.DefaultValue};
		};
		std::vector<FMaterialShaderEntryDescriptor> Descriptors;
		if (Entry) Descriptors.push_back(*Entry);
		else if (!Evaluation.Entries.empty())
			for (const auto& [Name, Projection] : Evaluation.Entries)
			{
				const auto* Descriptor = FindMaterialShaderEntry(Name.ShaderType);
				if (!Descriptor) return std::unexpected("Material shader entry is unavailable: " + Name.ShaderType);
				Descriptors.push_back(*Descriptor);
			}
		else Descriptors = GetMaterialShaderEntries();
		std::set<std::string_view> Modules, VertexIncludes, PassSources;
		for (const auto& Descriptor : Descriptors)
		{
			if (Descriptor.Domain != IR.GetDomain()) continue;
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
			if (IR.GetDomain() == EMaterialDomain::PostProcess && bVertex) continue;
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
				const auto Uses = Node.GetUses();
				const auto Input = [&](size_t Slot) -> const std::string& {
					return Expressions[Uses[Slot]];
				};
				std::string Expression;
				if (const auto* Call = Node.As<MIR::FShaderFunctionCall>())
				{
					Expression = std::format("MaterialFn_{}(", Call->GetIdentity());
					for (size_t I = 0; I < Uses.size(); ++I)
					{
						if (I) Expression += ", ";
						Expression += Input(I);
					}
					Expression += ")";
				}
				else if (const auto* Operator = Node.As<MIR::FOperator>())
				{
					switch (Operator->Op)
					{
					case MIR::EOperator::Add: Expression = std::format("({} + {})", Input(0), Input(1)); break;
					case MIR::EOperator::Subtract: Expression = std::format("({} - {})", Input(0), Input(1)); break;
					case MIR::EOperator::Multiply: Expression = std::format("({} * {})", Input(0), Input(1)); break;
					case MIR::EOperator::Divide: Expression = std::format("({} / {})", Input(0), Input(1)); break;
					case MIR::EOperator::Minimum: Expression = std::format("min({}, {})", Input(0), Input(1)); break;
					case MIR::EOperator::Maximum: Expression = std::format("max({}, {})", Input(0), Input(1)); break;
					case MIR::EOperator::Negate: Expression = std::format("(-{})", Input(0)); break;
					case MIR::EOperator::OneMinus: Expression = std::format("(1.0 - {})", Input(0)); break;
					case MIR::EOperator::Absolute: Expression = std::format("abs({})", Input(0)); break;
					case MIR::EOperator::Saturate: Expression = std::format("saturate({})", Input(0)); break;
					case MIR::EOperator::Normalize: Expression = Node.ResultType == EMaterialProgramValueType::Float ? "1.0f" : Node.ResultType == EMaterialProgramValueType::Float3
						? std::format("MaterialSafeNormalize({})", Input(0)) : std::format("normalize({})", Input(0)); break;
					case MIR::EOperator::Clamp: Expression = std::format("clamp({}, {}, {})", Input(0), Input(1), Input(2)); break;
					case MIR::EOperator::Lerp: Expression = std::format("lerp({}, {}, {})", Input(0), Input(1), Input(2)); break;
					case MIR::EOperator::Sine: Expression = std::format("sin({})", Input(0)); break;
					case MIR::EOperator::Cosine: Expression = std::format("cos({})", Input(0)); break;
					case MIR::EOperator::Dot:
						Expression = IR.GetValues()[Uses[0]].ResultType == EMaterialProgramValueType::Float
							? std::format("({} * {})", Input(0), Input(1)) : std::format("dot({}, {})", Input(0), Input(1));
						break;
					case MIR::EOperator::Cross: Expression = std::format("cross({}, {})", Input(0), Input(1)); break;
					case MIR::EOperator::Length:
						Expression = IR.GetValues()[Uses[0]].ResultType == EMaterialProgramValueType::Float
							? std::format("abs({})", Input(0)) : std::format("length({})", Input(0));
						break;
					case MIR::EOperator::Distance:
						Expression = IR.GetValues()[Uses[0]].ResultType == EMaterialProgramValueType::Float
							? std::format("abs({} - {})", Input(0), Input(1)) : std::format("distance({}, {})", Input(0), Input(1));
						break;
					case MIR::EOperator::Pow: Expression = std::format("select({0} <= 2.980233e-8f, 0.0f, pow({0}, {1}))", Input(0), Input(1)); break;
					case MIR::EOperator::Sqrt: Expression = std::format("sqrt({})", Input(0)); break;
					case MIR::EOperator::Exp: Expression = std::format("exp({})", Input(0)); break;
					case MIR::EOperator::Log: Expression = std::format("log({})", Input(0)); break;
					case MIR::EOperator::Floor: Expression = std::format("floor({})", Input(0)); break;
					case MIR::EOperator::Ceil: Expression = std::format("ceil({})", Input(0)); break;
					case MIR::EOperator::Round: Expression = std::format("round({})", Input(0)); break;
					case MIR::EOperator::Frac: Expression = std::format("frac({})", Input(0)); break;
					case MIR::EOperator::Fmod: Expression = std::format("fmod({}, {})", Input(0), Input(1)); break;
					case MIR::EOperator::Step: Expression = std::format("step({}, {})", Input(0), Input(1)); break;
					case MIR::EOperator::SmoothStep: Expression = std::format("smoothstep({}, {}, {})", Input(0), Input(1), Input(2)); break;
					case MIR::EOperator::Sign: Expression = std::format("sign({})", Input(0)); break;
					case MIR::EOperator::Reflect: Expression = std::format("reflect({}, {})", Input(0), Input(1)); break;
					case MIR::EOperator::DecodeNormalRG: Expression = std::format("DecodeTextureNormal({})", Input(0)); break;
					case MIR::EOperator::BlendNormalsRNM: Expression = std::format("BlendSurfaceNormalsRNM({}, {})", Input(0), Input(1)); break;
					}
				}
				else if (Node.As<MIR::FVertexInterpolator>())
				{
				const auto Slot = std::ranges::find(Interpolators, Index, &FLinkedMaterialEvaluation::FInterpolator::ReadNode) - Interpolators.begin();
					Expression = std::format("input.interpolator{}", Slot);
				}
				else if (const auto* External = Node.As<MIR::FExternal>())
				{
					switch (External->Op)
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
						Expression = std::format("SelectAuthoredUV(input, {})", Input(0)); break;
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
					const auto& Coordinates = Input(0);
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
					const auto& Value = Input(0);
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
						if (const auto* Field = FindField(Parameter->GetId()))
						{
							constexpr std::array<std::string_view, 4> Swizzles{".x", ".xy", ".xyz", ""};
							Expression = std::format("Material.Value{}{}", Field->CompactIndex,
								Swizzles[static_cast<size_t>(Node.ResultType)]);
						}
						break;
					}
					case MIR::EParameter::TextureParameter:
					{
						if (const auto* Field = FindField(Parameter->GetId()))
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
					const auto& TextureNode = IR.GetValues()[Uses[0]];
					if (const auto* Field = FindField(TextureNode.Get<MIR::FParameter>().GetId()))
					{
						const auto Mode = TextureRead->Mode;
						const auto Method = Mode == EMaterialTextureReadMode::Level ? "SampleLevel"
							: Mode == EMaterialTextureReadMode::Bias ? "SampleBias"
							: Mode == EMaterialTextureReadMode::Grad ? "SampleGrad" : "Sample";
						const auto Coordinates = TextureRead->Op == MIR::ETexture::TextureSampleCube
							? std::format("((all(isfinite({0})) && dot({0}, {0}) > 0.0) ? {0} : float3(1,0,0))", Input(1)) : Input(1);
						Expression = std::format("{}.{}(MaterialSampler{}, {}", Input(0), Method, Field->CompactIndex, Coordinates);
						if (Mode == EMaterialTextureReadMode::Grad)
							Expression += ", " + Input(2) + ", " + Input(3);
						else if (Mode != EMaterialTextureReadMode::Implicit) Expression += ", " + Input(2);
						Expression += ")";
					}
				}
				else if (const auto* Composite = Node.As<MIR::FComposite>())
				{
					switch (Composite->Op)
					{
					case MIR::EComposite::MakeFloat2:
					case MIR::EComposite::MakeFloat3:
					case MIR::EComposite::MakeFloat4:
					{
						Expression = std::format("{}(", SlangType(Node.ResultType));
						for (size_t Slot = 0; Slot < Uses.size(); ++Slot)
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
					Expression = Input(0) + ".";
					for (uint8 Slot = 0; Slot < Mask->Length; ++Slot)
						Expression += Components[Mask->Components[Slot]];
				}
				if (Expression.empty())
				{
					OutSource.clear();
					return std::unexpected(std::format("Material IR node cannot be generated. [index {}]", Index));
				}
				if (Node.As<MIR::FConstant>() || Node.As<MIR::FSwizzle>()
					|| Node.ResultType == EMaterialProgramValueType::Texture2D || Node.ResultType == EMaterialProgramValueType::TextureCube)
					Expressions[Index] = std::move(Expression);
				else
				{
					Expressions[Index] = std::format("n{}", LocalIndex++);
					OutSource += std::format("    {} {} = {};\n", SlangType(Node.ResultType), Expressions[Index], Expression);
				}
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
				OutSource += IR.GetDomain() == EMaterialDomain::PostProcess ? "    return result;\n}\n" : "    return EvaluateMaterialSurface(result);\n}\n";
				if (EmitCustom) OutSource += "FMaterialSurface EvaluateGeneratedMaterial(VSOutput input)\n{\n"
					"    FMaterialCustomOutputs unused;\n    return EvaluateGeneratedMaterial(input, unused);\n}\n";
			}
		} // Stage-specific expression closures.
		if (IR.GetDomain() == EMaterialDomain::PostProcess) OutSource += "#define DURIN_GENERATED_MATERIAL_POSTPROCESS 1\n";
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

	auto GenerateWholeMaterialSlang(const FMaterialTranslatedProgram& Translation)
		-> FMaterialSourceGenerationResult
	{
		FMaterialSourceGenerationResult Result;
		const auto Error = GenerateMaterialProgramSlangImpl(
			Translation.IR, Translation.UniformExpressionSet.Layout, Translation.UniformExpressionSet.CollectionLayouts,
			Result.Source, Translation.Evaluation);
		Result.bSucceeded = static_cast<bool>(Error);
		if (!Error)
		{
			Result.Source.clear();
			Result.Diagnostics.push_back(MakeDiagnostic(Error.error()));
		}
		return Result;
	}

	// Both inspection and compilation project one linked entry with its frozen environment.
	struct FMaterialIRToSlangTranslation
	{
		const FMaterialTranslatedProgram& Translation;
		const FMaterialShaderEntryRequest& Contract;

		auto Generate() const -> std::expected<FGeneratedShaderCompileRequest, std::string>;
	};

	auto FMaterialIRToSlangTranslation::Generate() const -> std::expected<FGeneratedShaderCompileRequest, std::string>
	{
		if (!Translation) return std::unexpected("Material translation is unavailable.");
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
		if (const auto Generated = GenerateMaterialProgramSlangImpl(Translation.IR,
			Translation.UniformExpressionSet.Layout, Translation.UniformExpressionSet.CollectionLayouts, Request.Source,
			Translation.Evaluation, &Variant, &Resolved); !Generated)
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

	auto PrepareMaterialShaderJobs(const FMaterialTranslatedProgram& Translation) -> std::expected<std::vector<FGeneratedShaderCompileRequest>, std::string>
	{
		std::vector<FGeneratedShaderCompileRequest> Jobs;
		Jobs.reserve(Translation.Entries.size());
		for (const auto& Contract : Translation.Entries)
		{
			const FMaterialIRToSlangTranslation Translator{Translation, Contract};
			auto Request = Translator.Generate();
			if (!Request) return std::unexpected("Failed to generate material shader entry: " + Contract.Shader.ShaderType + ". " + Request.error());
			Jobs.push_back(std::move(*Request));
		}
		return Jobs;
	}
}
