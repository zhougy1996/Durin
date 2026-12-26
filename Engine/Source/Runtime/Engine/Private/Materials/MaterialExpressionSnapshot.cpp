#include "MaterialDiagnosticSources.h"
#include "MaterialShaderReload.h"
#include "Serialization/BinaryFormat.h"
#include "MaterialExpressionGraphBuilder.h"
#include "MaterialCompileTypes.h"
#include "MaterialTranslatedProgram.h"
#include "MaterialInputFingerprint.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialParameterCollection.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpressionFunctionIO.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionTextureParameter.h"
#include "Materials/MaterialExpressionCustomOutput.h"
#include "Materials/MaterialShaderMap.h"
#include "Asset/Asset.h"
#include "Asset/Load.h"

#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInstance.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	auto MIR::FGraphBuilderImpl::BuildCustomOutputs(const FMaterialGraphRoots* Demanded) -> void
	{
		std::set<std::string_view> Seen;
		for (auto* Expression : Expressions)
		{
			const auto* Output = Cast<DMaterialExpressionCustomOutput>(Expression);
			if (!Output) continue;
			const auto Name = Output->GetFunctionName();
			if (!Seen.insert(Name).second) { Fail(std::format("Duplicate custom material output {}.", Name)); return; }
			const auto& Family = Output->GetOutputDefinition();
			if (Demanded && !std::ranges::contains(Demanded->RequiredCustomOutputs, Name, &FMaterialCustomOutputDefinition::FunctionName))
			{ Fail(std::format("{} is incompatible with the selected shading model.", Name)); return; }
			BuildExpression(*Output);
			if (!Result.Diagnostics.empty()) return;
			for (const auto& Slot : Family.Outputs)
				if (!std::ranges::contains(Result.IR.CustomOutputRoots, Slot.Id, &FModule::FAttributeRoot::AttributeID))
				{ Fail(std::format("{} did not emit {}.", Name, Slot.Name)); return; }
		}
		if (Demanded)
			for (const auto& Family : Demanded->RequiredCustomOutputs)
				if (!Seen.contains(Family.FunctionName))
					Fail(std::format("The selected shading model requires {}.", Family.FunctionName));
	}

	template<typename RootOwner>
	auto MIR::FGraphBuilderImpl::FinishSurface(const RootOwner& Outputs,
		EMaterialDomain Domain, const FMaterialGraphRoots* Demanded,
		std::optional<uint32> PreviewOutput)
		-> MIR::FBuildResult
	{
		Result.IR.Domain = Domain;
		const auto& Attributes = *Outputs.GetExpressionInputDescription(EMaterialProperty::MP_MaterialAttributes)->Connection;
		const bool UseAttributes = Outputs.UsesMaterialAttributes();
		if (bValidateAuthoring)
		{
			BuildAllExpressions();
			// Retained wiring must stay structurally valid even when its mode is inactive.
			if (!UseAttributes && Attributes.IsConnected()) ResolveIndex(Attributes);
			if (UseAttributes)
				for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
					if (const auto& Link = *Outputs.GetExpressionInputForProperty(Field.Property); Link.IsConnected()) ResolveIndex(Link);
		}
		if ((!Demanded || UseAttributes) && !Attributes.IsConnected() && Attributes.OutputIndex != 0)
		{ Fail("Disconnected material attributes input has an output selector."); return Finish({}); }
		uint32 Aggregate = UseAttributes ? PreviewOutput.value_or(MIR::InvalidIndex) : MIR::InvalidIndex;
		if (UseAttributes && Attributes.IsConnected() && (!Demanded || !Demanded->Attributes.empty()))
		{
			Aggregate = ResolveIndex(Attributes);
			if (Aggregate != MIR::InvalidIndex && GetNode(Aggregate).ResultType != EMaterialProgramValueType::MaterialAttributes)
				Fail("Aggregate material output requires a Surface expression.");
		}
		for (const auto& Definition : FMaterialAttributeDefinitionMap::GetDefinitions())
		{
			if (Demanded && !Demanded->Attributes.contains(Definition.AttributeID)) continue;
			auto& Root = Result.IR.GetAttribute(Definition.Property);
			uint32 Index = MIR::InvalidIndex;
			if (!UseAttributes || !Demanded)
			{
				const auto Description = Outputs.GetExpressionInputDescription(Definition.Property);
				const auto& Stored = *Description->Numeric;
				const auto& Link = Stored.Connection;
				const auto Width = uint32(Description->Type) + 1;
				if (Stored.Constant.size() != Width || !std::ranges::all_of(Stored.Constant, [](float V) { return std::isfinite(V); })
					|| (!Link.IsConnected() && Link.OutputIndex != 0))
				{ Fail("Material attribute has an invalid selector or retained default."); break; }
				if (!UseAttributes)
				{
					if (SupportsMaterialRootConstant(Definition.Property) && Stored.UseConstant) Root.Literal = {Stored.Constant[0], Width > 1 ? Stored.Constant[1] : 0.f,
						Width > 2 ? Stored.Constant[2] : 0.f, Width > 3 ? Stored.Constant[3] : 0.f};
					if (Link.IsConnected()) Index = ResolveIndex(Link);
				}
			}
			if (Aggregate != MIR::InvalidIndex) Index = Attribute(Aggregate, Definition.Property);
			if (!UseAttributes && PreviewOutput && Definition.Property == EMaterialProperty::MP_EmissiveColor)
				Index = *PreviewOutput;
			if (Index != MIR::InvalidIndex && MaterialInputAllowsValidCast(
				MIR::FInstruction{MIR::FMakeMaterialAttributes{}}, uint32(Definition.Property)))
				Index = *TryValidCast(Index, Root.Type).GetIndex();
			if (Index == MIR::InvalidIndex || !Result.Diagnostics.empty()) continue;
			const auto Actual = GetNode(Index).GetSemantics();
			const bool Compatible = Actual.Type == Definition.Semantics.Type && MaterialStagesContain(Actual.Stages, Definition.Semantics.Stages);
			if (!Compatible)
			{
				Result.Diagnostics.push_back({.LocationKind = EMaterialProgramDiagnosticLocationKind::SurfaceOutput,
					.LocationIndex = uint32(Definition.Property),
					.Message = Actual.Type != Root.Type
						? std::format("Material output source has an incompatible type. [expected type {}] [actual type {}]", uint8(Root.Type), uint8(Actual.Type))
						: "Material output source has an incompatible evaluation stage.",
					.AttributeID = Definition.AttributeID});
				break;
			}
			Root.bExpression = true; Root.ExpressionIndex = Index;
		}

		if (Result.Diagnostics.empty() && !PreviewOutput) BuildCustomOutputs(Demanded);
		return Finish({});
	}

	auto MIR::FGraphBuilderImpl::FunctionPreviewInput(EMaterialProgramValueType Type) -> FValue
	{
		using T = EMaterialProgramValueType;
		constexpr std::array<float, 4> Zero{};
		if (Type <= T::Float4) return Literal(std::span(Zero).first(static_cast<size_t>(Type) + 1));
		if (Type == T::Texture2D || Type == T::TextureCube)
			return FTextureDefault{.Dimension = Type == T::TextureCube ? EMaterialTextureDimension::TextureCube : EMaterialTextureDimension::Texture2D};
		if (Type == T::MaterialAttributes)
			return Aggregate(InvalidIndex, [](EMaterialProperty) -> std::optional<uint32> { return {}; });
		return Fail("The preview input type is unsupported.");
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto MIR::FGraphBuilderImpl::FunctionPreviewColor(const FValue& Value, EMaterialProgramValueType Type) -> uint32
	{
		using T = EMaterialProgramValueType;
		if (!Result.Diagnostics.empty()) return InvalidIndex;
		if (const auto* Texture = Value.GetTexture())
		{
			if (Texture->Fallback == EMaterialTextureFallback::FlatRGNormal)
			{
				const auto RG = Literal(std::array{.5f, .5f});
				return Emit({.Instruction = FOperator{EOperator::DecodeNormalRG}, .ResultType = T::Float3, .Inputs = {RG}});
			}
			constexpr std::array White{1.f, 1.f, 1.f}, Black{0.f, 0.f, 0.f};
			return Literal(Texture->Fallback == EMaterialTextureFallback::White ? White : Black);
		}
		const auto* Index = Value.GetIndex();
		if (!Index || *Index == InvalidIndex) return Fail("The preview output has no renderable value.");
		if (Type == T::Float2)
		{
			const auto X = Emit({.Instruction = FSwizzle{1, {0}}, .ResultType = T::Float, .Inputs = {*Index}});
			const auto Y = Emit({.Instruction = FSwizzle{1, {1}}, .ResultType = T::Float, .Inputs = {*Index}});
			const auto Z = Literal(std::array{0.f});
			return Emit({.Instruction = EComposite::MakeFloat3, .ResultType = T::Float3, .Inputs = {X, Y, Z}});
		}
		if (Type == T::Texture2D || Type == T::TextureCube)
		{
			const bool bCube = Type == T::TextureCube;
			const auto Coordinate = bCube ? Literal(std::array{1.f, 0.f, 0.f}) : Coordinates();
			const auto Sample = Emit({.Instruction = FTextureRead{EMaterialTextureReadMode::Implicit,
				bCube ? ETexture::TextureSampleCube : ETexture::TextureSample2D},
				.ResultType = T::Float4, .Inputs = {*Index, Coordinate}});
			return ValidCast(Sample, T::Float3);
		}
		return ValidCast(*Index, T::Float3);
	}

	auto MIR::FGraphBuilderImpl::FinishFunctionPreview(const DMaterialFunction& Function,
		const FMaterialFunctionPort& Output, const FMaterialGraphRoots* Demanded) -> FBuildResult
	{
		Signature = &Function.GetFunctionSignature();
		FunctionPath = Function.GetObjectPath();
		bFunctionPreview = true;
		const auto Terminal = std::ranges::find_if(Expressions, [&](auto* Entry) {
			const auto* Expression = Cast<DMaterialExpressionFunctionOutput>(Entry);
			return Expression && Expression->Port.Id == Output.Id;
		});
		if (Terminal == Expressions.end())
		{
			Fail("The preview output has no terminal expression.", Output.Id);
			return Finish({});
		}
		Shared->ActiveFunctions.push_back(&Function);
		const auto OutputValue = Resolve({*Terminal});
		Shared->ActiveFunctions.pop_back();
		FMaterialRootInputs Roots;
		Roots.bUseMaterialAttributes = Output.Type == EMaterialProgramValueType::MaterialAttributes;
		const auto Value = Roots.bUseMaterialAttributes ? OutputValue.GetIndex() : nullptr;
		const auto PreviewValue = Value ? *Value : FunctionPreviewColor(OutputValue, Output.Type);
		if (!Result.Diagnostics.empty()) return Finish({});
		return FinishSurface(Roots, EMaterialDomain::Surface, Demanded, PreviewValue);
	}
#endif

	template<typename RootOwner>
	auto MIR::FGraphBuilderImpl::ValidateSurface(std::span<DMaterialExpression* const> Expressions,
		const RootOwner& Outputs, FXxHash128* OutCodeFingerprint) -> FMaterialProgramValidationResult
	{
		MIR::FGraphBuilderImpl Context(Expressions);
		Context.bValidateAuthoring = true;
		auto Built = Context.FinishSurface(Outputs);
		if (Built && OutCodeFingerprint)
		{
			FXxHash128Builder Hash;
			if (!MaterialBuildPrivate::AppendMaterialIRFingerprint(Hash, Built.IR))
				return {.Diagnostics = {{.Message = "Material validation IR exceeds fingerprint bounds."}}};

			// Switches forward a selected value and opaque calls can share an output by type.
			// Inactive roots and forwarded values lose their endpoints during lowering.
			const auto SwitchKind = [](const DMaterialExpression* Node) -> std::optional<EAuthoring> {
				if (Cast<DMaterialExpressionStaticSwitch>(Node)) return EAuthoring::StaticSwitch;
				if (Cast<DMaterialExpressionQualitySwitch>(Node)) return EAuthoring::QualitySwitch;
				if (Cast<DMaterialExpressionFeatureLevelSwitch>(Node)) return EAuthoring::FeatureLevelSwitch;
				return {};
			};
			const auto Link = [&](const FMaterialExpressionInput& Input, uint32 Owner, uint32 Slot, bool RetainEndpoint) {
				const auto* Source = Input.Expression.Get();
				if (!Input.IsConnected() || (!RetainEndpoint && !SwitchKind(Source) && !Input.GetOutputId().IsValid())) return;
				const auto Found = Context.ExpressionIndices.find(Source->Id);
				if (Found == Context.ExpressionIndices.end()) return;
				Hash.UpdateValue(Owner);
				Hash.UpdateValue(Slot);
				Hash.UpdateValue(Found->second);
				Hash.UpdateValue(Input.OutputIndex);
			};
			for (uint32 Index = 0; Index < Expressions.size(); ++Index)
			{
				auto* Node = Expressions[Index];
				const auto Switch = SwitchKind(Node);
				if (Switch) Hash.UpdateValue(*Switch);
				Node->VisitStoredInputs([&](uint32 Slot, FMaterialExpressionInput& Input) {
					Link(Input, Index, Slot, Switch.has_value());
					if (const auto Default = Node->GetNumericInputDefault(static_cast<int32>(Slot)))
					{
						Hash.UpdateValue(Default->UseConstant);
						Hash.UpdateValue(static_cast<uint32>(Default->Constant.size()));
						for (float V : Default->Constant) Hash.UpdateValue(V);
					}
				});
				if (const auto* Bool = Cast<DMaterialExpressionStaticBool>(Node))
				{
					Hash.UpdateValue(Bool->DeclarationId);
					Hash.Update(Bool->Name.ToString());
					Hash.UpdateValue(Bool->DefaultValue);
				}
				if (const auto* Texture = Cast<DMaterialExpressionTextureParameter>(Node))
					Hash.UpdateValue(Texture->TextureUsage);
#if DURIN_WITH_EDITORONLY_DATA
				if (const auto* Call = Cast<DMaterialExpressionFunctionCall>(Node))
				{
					Hash.UpdateValue(FObjectKey(Call->Function.Get()).GetHash());
					Hash.UpdateValue(static_cast<uint32>(Call->FunctionInputs.size()));
					for (const auto& Binding : Call->FunctionInputs)
					{
						Hash.UpdateValue(Binding.InputId);
						Hash.UpdateValue(Binding.ExpectedType);
						Hash.UpdateValue(Binding.Input.IsConnected());
						Hash.UpdateValue(static_cast<uint32>(Binding.InputDefault.size()));
						for (float V : Binding.InputDefault) Hash.UpdateValue(V);
					}
					Hash.UpdateValue(static_cast<uint32>(Call->FunctionOutputs.size()));
					for (const auto& Output : Call->FunctionOutputs)
					{
						Hash.UpdateValue(Output.OutputId);
						Hash.UpdateValue(Output.ExpectedType);
					}
				}
#endif
			}
			const bool UseAttributes = Outputs.UsesMaterialAttributes();
			Hash.UpdateValue(UseAttributes);
			Link(*Outputs.GetExpressionInputDescription(EMaterialProperty::MP_MaterialAttributes)->Connection,
				InvalidIndex, uint32(EMaterialProperty::MP_MaterialAttributes), true);
			for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
			{
				const auto Stored = *Outputs.GetExpressionInputDescription(Field.Property)->Numeric;
				Link(Stored.Connection, InvalidIndex, uint32(Field.Property), UseAttributes);
				Hash.UpdateValue(Stored.UseConstant);
				for (float V : Stored.Constant) Hash.UpdateValue(V);
			}
			*OutCodeFingerprint = Hash.Finalize();
		}
		return {.bSucceeded = static_cast<bool>(Built), .Diagnostics = std::move(Built.Diagnostics)};
	}

	auto MIR::FGraphBuilder::FinishSurface(const FMaterialRootInputs& Outputs) -> MIR::FBuildResult
	{
		return Impl->FinishSurface(Outputs);
	}

	auto MIR::FGraphBuilder::ValidateSurface(std::span<DMaterialExpression* const> Expressions,
		const FMaterialRootInputs& Outputs, FXxHash128* OutCodeFingerprint) -> FMaterialProgramValidationResult
	{
		return FGraphBuilderImpl::ValidateSurface(Expressions, Outputs, OutCodeFingerprint);
	}

#if DURIN_WITH_EDITORONLY_DATA
	static auto ValidateOwnedExpressionGraph(const FMaterialExpressionCollection& Collection,
		const auto& Outputs, FXxHash128* OutCodeFingerprint) -> FMaterialProgramValidationResult
	{
		std::vector<DMaterialExpression*> Expressions;
		for (const auto& Expression : Collection.Expressions) Expressions.push_back(Expression.Get());
		const std::unordered_set<DMaterialExpression*> Members(Expressions.begin(), Expressions.end());
		const auto InBody = [&](const FMaterialExpressionInput& Link) {
			return Link.OutputIndex >= 0 && (!Link.Expression || Members.contains(Link.Expression.Get()));
		};
		if (!InBody(*Outputs.GetExpressionInputDescription(EMaterialProperty::MP_MaterialAttributes)->Connection))
			return {.Diagnostics = {{.Message = "Material Attributes refers outside the material body or has a negative selector."}}};
		for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
			if (!InBody(*Outputs.GetExpressionInputForProperty(Field.Property)))
				return {.Diagnostics = {{.Message = "Property input refers outside the material body or has a negative selector.", .AttributeID = Field.AttributeID}}};
		return MIR::FGraphBuilderImpl::ValidateSurface(Expressions, Outputs, OutCodeFingerprint);
	}

	auto DMaterial::ValidateExpressionGraph(FXxHash128* Fingerprint) const -> FMaterialProgramValidationResult
	{
		return ValidateOwnedExpressionGraph(GetExpressionCollection(), *this, Fingerprint);
	}

	auto DMaterial::ValidateExpressionGraph(const FMaterialExpressionCollection& Collection,
		const FMaterialRootInputs& Outputs, FXxHash128* Fingerprint) -> FMaterialProgramValidationResult
	{
		return ValidateOwnedExpressionGraph(Collection, Outputs, Fingerprint);
	}
#endif

#if DURIN_WITH_EDITORONLY_DATA
	static auto FindExpressionOwner(const DMaterialInterface& Material) -> const DMaterial*
	{
		const DMaterialInterface* Root = &Material;
		for (uint32 Depth = 0; Root && Root->GetParent() && Depth < MaterialMaximumParentDepth; ++Depth) Root = Root->GetParent();
		return Cast<DMaterial>(Root);
	}
#endif

	enum class EMaterialCapturePurpose { Compilation, ParameterReachability };

	static auto CaptureMaterialInputs(const DMaterialInterface& Material, FMaterialCompilerEnvironment Environment,
		EMaterialCapturePurpose Purpose, FMaterialShaderMapLayoutPtr& Selection)
		-> FMaterialCompilerSnapshotResult
	{
		check(IsInGameThread());
		FMaterialCompilerSnapshotResult Result;
#if !DURIN_WITH_EDITORONLY_DATA
		Result.Diagnostics.push_back({.Message = "Material has no typed expression owner."});
		return Result;
#else
		const auto* Owner = FindExpressionOwner(Material);
		if (!Owner)
		{
			Result.Diagnostics.push_back({.Message = "Material has no typed expression owner."});
			return Result;
		}
		// Authored requests already resolved the dependency closure when building their ID.
		if (!Selection)
		{
			if (auto Resolved = ResolveMaterialExpressionDependencies(Material, Environment); !Resolved)
			{
				Result.Diagnostics.push_back({.Message = Resolved.error()});
				return Result;
			}
		}
		const auto* Function = Owner->GetFunctionPreviewSource();
		const FMaterialFunctionPort* PreviewOutput = nullptr;
		if (Function)
		{
			const auto& Outputs = Function->GetFunctionSignature().Outputs;
			const auto Output = std::ranges::find(Outputs, Owner->GetFunctionPreviewOutput(), &FMaterialFunctionPort::Id);
			if (Output == Outputs.end())
			{
				Result.Diagnostics.push_back({.Message = "The preview output no longer exists."});
				return Result;
			}
			PreviewOutput = &*Output;
		}
		std::vector<DMaterialExpression*> Expressions;
		const auto& SourceExpressions = Function ? Function->GetExpressionCollection() : Owner->GetExpressionCollection();
		for (const auto& Expression : SourceExpressions.Expressions) Expressions.push_back(Expression.Get());
		const bool ForCompilation = Purpose == EMaterialCapturePurpose::Compilation;
		const auto Properties = Selection ? Selection->ShaderProperties : Material.GetStaticProperties();
		const auto Domain = Owner->GetDomain();
		if (ForCompilation && !Selection)
		{
			Selection = AcquireMaterialShaderMapLayout(Properties, Environment, Domain);
			Selection->SelectDependencies(Environment);
		}
		const auto* Demanded = ForCompilation ? &Selection->GraphRoots : nullptr;
		std::vector<FMaterialFunctionOwnerStamp> Owners;
		if (Function) Owners.push_back({FObjectKey(Function), Function->GetObjectPath(), Function->GetFunctionRevision()});
		MIR::FGraphBuilderImpl Context(Expressions, {.FindFunction = [&](const DMaterialFunctionInterface& Function)
			-> std::optional<MIR::FFunctionBody> {
			const auto* Concrete = Cast<DMaterialFunction>(&Function);
			if (!Concrete) return std::nullopt;
			Owners.push_back({FObjectKey(const_cast<DMaterialFunction*>(Concrete)), Concrete->GetObjectPath(), Concrete->GetFunctionRevision()});
			return Concrete->GetExpressionBody();
		}, .Quality = Environment.Quality, .FeatureLevel = Environment.FeatureLevel,
			.StaticBools = Environment.StaticBools}, ForCompilation);
		auto Built = Function ? Context.FinishFunctionPreview(*Function, *PreviewOutput, Demanded)
			: Context.FinishSurface(*Owner, Domain, Demanded);
		if (!Built)
		{
			Result.Diagnostics = std::move(Built.Diagnostics);
			return Result;
		}
		MIR::FCompilerInput Snapshot{{.IR = std::move(Built.IR), .Parameters = std::move(Built.Parameters),
			.Collections = std::move(Built.Collections),
			.StaticProperties = Properties, .Sources = std::move(Built.Sources)}, std::move(Environment)};
		std::ranges::sort(Owners, {}, &FMaterialFunctionOwnerStamp::AssetPath);
		Result.Snapshot.emplace(FMaterialCompilerSnapshot{std::move(Snapshot), std::move(Owners)});
		return Result;
#endif
	}

	auto SnapshotMaterialCompilerInput(const DMaterialInterface& Material, FMaterialCompilerEnvironment Environment)
		-> FMaterialCompilerSnapshotResult
	{
		FMaterialShaderMapLayoutPtr Selection;
		return SnapshotMaterialCompilerInput(Material, std::move(Environment), Selection);
	}

	auto SnapshotMaterialCompilerInput(const DMaterialInterface& Material, FMaterialCompilerEnvironment Environment,
		FMaterialShaderMapLayoutPtr& Selection) -> FMaterialCompilerSnapshotResult
	{
		return CaptureMaterialInputs(Material, std::move(Environment), EMaterialCapturePurpose::Compilation, Selection);
	}


#if DURIN_WITH_EDITORONLY_DATA
	struct FMaterialCachedExpressionData
	{
		struct FCollection
		{
			FWeakObjectPtr Owner;
			uint64 Schema, Defaults;
			std::string Path;
		};
		std::vector<FMaterialStaticBoolValue> StaticBools;
		std::unordered_map<FName, FGuid> StaticNames;
		std::set<std::string> ShaderFunctions;
		FXxHash128 DependencyHash{};
		std::string Error;
		std::vector<FMaterialFunctionOwnerStamp> Functions;
		std::vector<FCollection> Collections;
		// Captures carry source ordinals for this exact graph generation. Resources own their lifetime.
		mutable std::unordered_map<FXxHash128, std::weak_ptr<const FMaterialGraphCapture>> Captures;

		// Source ordinals belong to this base graph generation and shader configuration.
		mutable std::unordered_map<FMaterialShaderMapId, std::vector<MIR::FSource>> ExpressionSources;

		auto IsCurrent() const -> bool
		{
			return AreMaterialFunctionOwnersCurrent(Functions) && std::ranges::all_of(Collections, [](const FCollection& Stamp) {
				const auto* Asset = Cast<DMaterialParameterCollection>(Stamp.Owner.Get());
				return IsValid(Asset) && Asset->GetSchemaRevision() == Stamp.Schema
					&& Asset->GetDefaultsRevision() == Stamp.Defaults && Asset->GetObjectPath() == Stamp.Path;
			});
		}
	};

	auto DMaterial::GetCachedExpressionData() const -> std::shared_ptr<const FMaterialCachedExpressionData>
	{
		check(IsInGameThread());
		if (CachedExpressionData && CachedExpressionData->IsCurrent()) return CachedExpressionData;
		auto Data = std::make_shared<FMaterialCachedExpressionData>();
		const auto* RootBody = &GetExpressionCollection();
		std::set<FGuid> FunctionIds;
		std::set<std::tuple<FGuid, uint32, uint32, FGuid>> CollectionLayouts;
		std::map<FGuid, std::pair<FName, bool>> StaticDeclarations;
		std::unordered_set<DMaterialFunction*> Functions;
		std::unordered_set<DMaterialParameterCollection*> Collections;
		std::vector<const FMaterialExpressionCollection*> Pending;
		if (FunctionPreviewOutput.IsValid())
		{
			if (auto* Function = GetFunctionPreviewSource())
			{
				Functions.insert(Function);
				FunctionIds.insert(Function->GetStateId());
				Data->Functions.push_back({FObjectKey(Function), Function->GetObjectPath(), Function->GetFunctionRevision()});
				Pending.push_back(&Function->GetExpressionCollection());
			}
			else Data->Error = "The function preview source is no longer available.";
		}
		else Pending.push_back(RootBody);
		while (!Pending.empty())
		{
			const auto* Body = Pending.back();
			Pending.pop_back();
			for (const auto& Expression : Body->Expressions)
			{
				if (Expression && !Expression->GetShaderFunctionSource().empty())
					Data->ShaderFunctions.emplace(Expression->GetShaderFunctionSource());
				if (const auto* Declaration = Cast<DMaterialExpressionStaticBool>(Expression.Get()); Declaration && Body == RootBody)
				{
					const auto Existing = StaticDeclarations.find(Declaration->DeclarationId);
					const auto ExistingName = Data->StaticNames.find(Declaration->Name);
					if (!Declaration->DeclarationId.IsValid() || Declaration->Name.IsNone()
						|| (Existing == StaticDeclarations.end()
							&& StaticDeclarations.size() >= MaterialMaxStaticBoolDeclarations)
						|| (Existing != StaticDeclarations.end()
							&& Existing->second != std::pair{Declaration->Name, Declaration->DefaultValue})
						|| (ExistingName != Data->StaticNames.end()
							&& ExistingName->second != Declaration->DeclarationId))
					{
						Data->Error = "Static bool declarations require unique valid GUIDs and names and are bounded to 32 per root.";
						continue;
					}
					if (Existing == StaticDeclarations.end())
					{
						StaticDeclarations.emplace(Declaration->DeclarationId,
							std::pair{Declaration->Name, Declaration->DefaultValue});
						Data->StaticNames.emplace(Declaration->Name, Declaration->DeclarationId);
					}
				}
				if (auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get()))
				{
					auto* Function = Cast<DMaterialFunction>(Call->Function.Get());
					if (!Function) continue;
					FunctionIds.insert(Function->GetStateId());
					if (Functions.insert(Function).second)
					{
						Data->Functions.push_back({FObjectKey(Function), Function->GetObjectPath(), Function->GetFunctionRevision()});
						Pending.push_back(&Function->GetExpressionCollection());
					}
				}
				else if (auto* Parameter = Cast<DMaterialExpressionCollectionParameter>(Expression.Get()))
				{
					auto* Asset = Parameter->Collection.Get();
					if (!Asset) continue;
					if (!Collections.insert(Asset).second) continue;
					Data->Collections.push_back({FWeakObjectPtr(Asset), Asset->GetSchemaRevision(), Asset->GetDefaultsRevision(), Asset->GetObjectPath()});
					const auto Layout = Asset->BuildLayout();
					if (Layout)
						CollectionLayouts.emplace(Asset->GetCollectionId(), Layout->SchemaVersion,
							Layout->UniformLayout.Identity.Version, Layout->UniformLayout.Identity.Id);
					else
						CollectionLayouts.emplace(Asset->GetCollectionId(), 0, 0, FGuid{});
				}
			}
		}
		for (const auto& [Id, Declaration] : StaticDeclarations) Data->StaticBools.push_back({Id, Declaration.second});
		FBinaryWriter Dependencies;
		Dependencies.WriteU32(static_cast<uint32>(FunctionIds.size()));
		for (const auto& Id : FunctionIds) Dependencies.WriteGuid(Id);
		Dependencies.WriteU32(static_cast<uint32>(CollectionLayouts.size()));
		for (const auto& [Id, Schema, Version, Layout] : CollectionLayouts)
		{
			Dependencies.WriteGuid(Id);
			Dependencies.WriteU32(Schema);
			Dependencies.WriteU32(Version);
			Dependencies.WriteGuid(Layout);
		}
		Data->DependencyHash = FXxHash128::HashBuffer(Dependencies.GetBytes());
		return CachedExpressionData = std::move(Data);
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
		const auto& Outputs = Function.GetFunctionSignature().Outputs;
		const auto Port = std::ranges::find(Outputs, Output, &FMaterialFunctionPort::Id);
		if (Port == Outputs.end()) return std::unexpected("The preview output no longer exists.");
		if (Port->Type > EMaterialProgramValueType::MaterialAttributes)
			return std::unexpected("The preview output type is unsupported.");
		FMaterialStaticProperties Properties;
		if (Port->Type != EMaterialProgramValueType::MaterialAttributes) Properties.ShadingModel = EMaterialShadingModel::Unlit;
		SetEditCompileMode(EMaterialEditCompileMode::Manual);
		if (const auto Applied = SetStaticProperties(Properties); !Applied) return Applied;
		FunctionPreviewSource = &Function;
		FunctionPreviewOutput = Output;
		CachedExpressionData.reset();
		AdvanceAuthoredRevision();
		ScheduleMaterialEdit();
		return {};
	}
#endif

	auto ResolveMaterialExpressionDependencies(const DMaterialInterface& Material, FMaterialCompilerEnvironment& Environment)
		-> std::expected<void, std::string>
	{
#if DURIN_WITH_EDITORONLY_DATA
		const auto* Owner = FindExpressionOwner(Material);
		if (!Owner) return std::unexpected("Material has no typed expression owner.");
		const auto Summary = Owner->GetCachedExpressionData();
		if (!Summary->Error.empty()) return std::unexpected(Summary->Error);
		Environment.BaseMaterialId = Owner->GetStateId();
		Environment.ExpressionDependencies = Summary->DependencyHash;
		FBinaryWriter Sources;
		for (const auto& Path : Summary->ShaderFunctions)
		{
			const auto Body = MaterialReload::LoadFunctionBody(Path);
			if (!Body) return std::unexpected(Body.error());
			const auto Hash = FXxHash128::HashBuffer(*Body);
			Sources.WriteString(Path);
			Sources.WriteHash128(Hash);
			auto It = std::ranges::find(Environment.Dependencies, Path, &FMaterialCompilerDependency::VirtualPath);
			if (It == Environment.Dependencies.end()) Environment.Dependencies.push_back({Path, Hash});
			else It->ContentHash = Hash;
		}
		if (!Summary->ShaderFunctions.empty())
		{
			Sources.WriteHash128(Summary->DependencyHash);
			Environment.ExpressionDependencies = FXxHash128::HashBuffer(Sources.GetBytes());
		}
		auto& StaticBools = Environment.StaticBools;
		StaticBools = Summary->StaticBools;
		std::vector<const DMaterialInstance*> Instances;
		for (const DMaterialInterface* Layer = &Material; Layer && Layer != Owner; Layer = Layer->GetParent())
			if (const auto* Instance = Cast<DMaterialInstance>(Layer)) Instances.push_back(Instance);
		for (const auto* Instance : Instances | std::views::reverse)
			for (const auto& Override : Instance->GetEnabledStaticBoolOverrides())
			{
				const auto Named = Summary->StaticNames.find(Override.ParameterInfo.Name);
				const auto Found = Override.ParameterInfo.IsGlobal() && Named != Summary->StaticNames.end()
					? std::ranges::find(StaticBools, Named->second, &FMaterialStaticBoolValue::DeclarationId)
					: StaticBools.end();
				if (Found == StaticBools.end())
				{
					return std::unexpected("A static bool override does not match a root declaration.");
				}
				Found->Value = Override.Value;
			}
		return {};
#else
		return std::unexpected("Material has no typed expression owner.");
#endif
	}

	FMaterialGraphCapture::FMaterialGraphCapture(MIR::FGraphSnapshot&& Input, const FMaterialCompilerEnvironment& Environment,
		const FMaterialShaderMapLayout& Layout, std::weak_ptr<const FMaterialCachedExpressionData> Summary)
		: Graph(std::move(Input))
		, InputIdentity(MaterialBuildPrivate::HashMaterialInput(Graph, Environment, Layout.GetVariants()))
		, ExpressionData(std::move(Summary))
	{
	}

	auto FMaterialGraphCapture::MatchesExpressionData(const DMaterialInterface& Material) const -> bool
	{
#if DURIN_WITH_EDITORONLY_DATA
		const auto* Base = FindExpressionOwner(Material);
		return Base && Base->GetCachedExpressionData() == ExpressionData.lock();
#else
		return false;
#endif
	}

	auto FindMaterialUniformCollection(const DMaterialInterface& Material, FGuid Id, std::string_view AssetPath)
		-> DMaterialParameterCollection*
	{
#if DURIN_WITH_EDITORONLY_DATA
		if (const auto* Base = FindExpressionOwner(Material))
		{
			for (const auto& Stamp : Base->GetCachedExpressionData()->Collections)
				if (auto* Collection = Cast<DMaterialParameterCollection>(Stamp.Owner.Get()); IsValid(Collection)
					&& Collection->GetCollectionId() == Id && (AssetPath.empty() || Stamp.Path == AssetPath))
					return Collection;
		}
#endif
		return nullptr;
	}

	auto ResolveMaterialExpressionSources(const DMaterialInterface& Material, const FMaterialShaderMap& Map)
		-> std::vector<MIR::FSource>
	{
#if DURIN_WITH_EDITORONLY_DATA
		const auto* Base = FindExpressionOwner(Material);
		if (!Base || !Map.SourceMap) return {};
		const auto& SourceIndices = *Map.SourceMap;
		const auto Summary = Base->GetCachedExpressionData();
		auto& Cache = Summary->ExpressionSources;
		auto It = Cache.find(Map.ShaderMapId);
		if (It == Cache.end())
		{
			if (SourceIndices.empty()) return {};
			FMaterialCompilerEnvironment Environment;
			FMaterialShaderMapLayoutPtr Selection;
			const auto Id = BuildMaterialShaderMapId(Environment, Material, {Map.GetCompilationOutput().FeatureLevel, Map.GetCompilationOutput().Quality}, Selection);
			if (!Id || *Id != Map.ShaderMapId) return {};
			auto Snapshot = SnapshotMaterialCompilerInput(Material, std::move(Environment), Selection);
			if (!Snapshot) return {};
			It = Cache.emplace(Map.ShaderMapId, std::move(Snapshot.Snapshot->Input.Sources)).first;
		}
		if (SourceIndices.empty()) return It->second;
		return MaterialBuildPrivate::RebindMaterialSources(It->second, SourceIndices);
#else
		return {};
#endif
	}

	auto FindCapturedMaterialInput(const DMaterialInterface& Material, FXxHash128 GraphKey) -> std::shared_ptr<const FMaterialGraphCapture>
	{
#if DURIN_WITH_EDITORONLY_DATA
		if (const auto* Base = FindExpressionOwner(Material))
		{
			const auto Summary = Base->GetCachedExpressionData();
			const auto Found = Summary->Captures.find(GraphKey);
			if (Found != Summary->Captures.end())
				if (auto Capture = Found->second.lock()) return Capture;
		}
#endif
		return {};
	}

	auto FMaterialResource::CaptureGraph(const DMaterialInterface& Owner, FMaterialShaderMapId Id, FXxHash128 GraphKey,
		FMaterialCompilerEnvironment& Environment, FMaterialShaderMapLayoutPtr& Selection,
		std::vector<FMaterialProgramDiagnostic>& Diagnostics) const -> std::shared_ptr<const FMaterialGraphCapture>
	{
#if DURIN_WITH_EDITORONLY_DATA
		const auto* Base = GetMaterial();
		if (!Base) { Diagnostics.push_back({.Message = "Material has no typed expression owner."}); return {}; }
		auto Snapshot = SnapshotMaterialCompilerInput(Owner, std::move(Environment), Selection);
		if (!Snapshot) { Diagnostics = std::move(Snapshot.Diagnostics); return {}; }
		auto& Captured = Snapshot.Snapshot->Input;
		Environment = std::move(Captured.Environment);
		const auto Summary = Base->GetCachedExpressionData();
		auto Cached = std::make_shared<const FMaterialGraphCapture>(std::move(Captured), Environment, *Selection, Summary);
		if (Cached->InputIdentity.IsZero()) { Diagnostics.push_back({.Message = "Material input exceeds the fingerprint bounds."}); return {}; }
		std::erase_if(Summary->Captures, [](const auto& Pair) { return Pair.second.expired(); });
		Summary->Captures.insert_or_assign(GraphKey, Cached);
		Summary->ExpressionSources.insert_or_assign(Id, Cached->Graph.Sources);
		return Cached;
#else
		Diagnostics.push_back({.Message = "Material has no typed expression owner."});
		return {};
#endif
	}

	auto AreMaterialFunctionOwnersCurrent(std::span<const FMaterialFunctionOwnerStamp> Owners) -> bool
	{
		check(IsInGameThread());
		for (const auto& Stamp : Owners)
		{
			const auto* Owner = Cast<DMaterialFunctionInterface>(Stamp.Owner.ResolveObjectPtr());
			if (!Owner || Owner->GetFunctionRevision() != Stamp.Revision || Owner->GetObjectPath() != Stamp.AssetPath) return false;
		}
		return true;
	}

	auto DMaterialInterface::GetParameterReachability() const
		-> std::shared_ptr<const FMaterialParameterReachability>
	{
		check(IsInGameThread());
		if (IsDynamicInstance() || GetAssetRuntimeConfiguration().RequiresCookedPayload())
		{
			const auto Program = GetGameThreadShaderMap();
			if (Program && ParameterReachability && ParameterReachabilityProgram.lock() == Program)
				return ParameterReachability;
			auto Result = std::make_shared<FMaterialParameterReachability>();
			if (!Program)
			{
				Result->Validation.Diagnostics.push_back({.Message = "Material has no accepted compiled program."});
				return Result;
			}
			for (const auto& Parameter : Program->GetUniformExpressionSet().ActiveParameters)
				if (const auto* Name = Parameter.Id.GetName()) Result->ParameterNames.insert(*Name);
			Result->Validation.bSucceeded = true;
			ParameterReachabilityProgramRevision = 0;
			ParameterReachabilityFunctionOwners.clear();
			ParameterReachabilityProgram = Program;
			ParameterReachability = Result;
			return Result;
		}

		FResolvedMaterialProperties Properties;
		const auto Error = ResolveMaterialProperties(*this, Properties);
		if (!Error)
		{
			auto Result = std::make_shared<FMaterialParameterReachability>();
			Result->Validation.Diagnostics.push_back({.Message = std::move(Error.error())});
			return Result;
		}
		const auto* Root = Cast<DMaterial>(Properties.Root.ResolveObjectPtr());
		// Structural reachability is independent of instance values and static properties.
		// Store it on the graph owner so all instances share the same analysis.
		if (Root != this) return Root->GetParameterReachability();
		const auto Revision = Root->GetMaterialProgramRevision();
		if (ParameterReachability && ParameterReachabilityProgramRevision == Revision
			&& AreMaterialFunctionOwnersCurrent(ParameterReachabilityFunctionOwners)) return ParameterReachability;

		auto Result = std::make_shared<FMaterialParameterReachability>();
		FMaterialShaderMapLayoutPtr Selection;
		auto Capture = CaptureMaterialInputs(*this, {}, EMaterialCapturePurpose::ParameterReachability, Selection);
		Result->Validation = {.bSucceeded = static_cast<bool>(Capture), .Diagnostics = std::move(Capture.Diagnostics)};
		if (!Capture) return Result;
		const auto& Snapshot = Capture.Snapshot->Input;
		std::vector<uint32> Pending;
		if (Snapshot.IR.bAggregateAttributes) Pending.push_back(Snapshot.IR.AggregateAttributesIndex);
		for (const auto& Input : Snapshot.IR.GetRoots())
			if (Input.bExpression) Pending.push_back(Input.ExpressionIndex);
		std::vector<bool> Visited(Snapshot.IR.Nodes.size());
		while (!Pending.empty())
		{
			const auto Index = Pending.back(); Pending.pop_back();
			if (Visited[Index]) continue;
			Visited[Index] = true;
			const auto& Node = Snapshot.IR.Nodes[Index];
			const auto Id = Node.GetParameterId();
			if (const auto* Name = Id.GetName()) Result->ParameterNames.emplace(*Name);
			Pending.insert(Pending.end(), Node.Inputs.begin(), Node.Inputs.end());
		}
		ParameterReachabilityProgram.reset();
		ParameterReachabilityProgramRevision = Revision;
		ParameterReachabilityFunctionOwners = std::move(Capture.Snapshot->FunctionOwners);
		ParameterReachability = Result;
		return Result;
	}
}
