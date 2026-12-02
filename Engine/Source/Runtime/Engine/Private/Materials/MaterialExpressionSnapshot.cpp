#include "Serialization/BinaryFormat.h"
#include "MaterialInstructionEncoding.h"
#include "MaterialExpressionGraphBuilder.h"
#include "MaterialCompileTestSupport.h"
#include "MaterialCompileTypes.h"
#include "MaterialPreparedProgram.h"
#include "MaterialTranslationCodec.h"
#include "Materials/MaterialExpressionCollectionParameter.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialAttributeDefinitionMap.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialExpressionIO.h"
#include "Materials/MaterialExpressionSwitch.h"
#include "Materials/MaterialExpressionCustomOutput.h"
#include "Materials/MaterialShaderMap.h"
#include "Asset/Asset.h"

#include "Materials/Material.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialInstance.h"
#include "Threading/RunnableThread.h"

namespace Durin
{
	auto MIR::FGraphBuilderImpl::BuildCustomOutputs(std::optional<EMaterialShadingModel> Model) -> void
	{
		std::set<std::string_view> Seen;
		for (const auto& [Id, Expression] : Expressions)
		{
			const auto* Output = Cast<DMaterialExpressionCustomOutput>(Expression);
			if (!Output) continue;
			const auto Name = Output->GetFunctionName();
			if (!Seen.insert(Name).second) { Fail(std::format("Duplicate custom material output {}.", Name)); return; }
			if (bValidateAuthoring) AuthoringCodeHash.UpdateValue(Id);
			const auto& Family = Output->GetOutputDefinition();
			if (Model && Family.ShadingModel != *Model)
			{ Fail(std::format("{} is incompatible with the selected shading model.", Name)); return; }
			BuildExpression(*Output);
			if (!Result.Diagnostics.empty()) return;
			for (const auto& Slot : Family.Outputs)
				if (!std::ranges::contains(Result.IR.CustomOutputRoots, Slot.Id, &FModule::FAttributeRoot::AttributeID))
				{ Fail(std::format("{} did not emit {}.", Name, Slot.Name)); return; }
		}
		for (const auto& Family : GetMaterialCustomOutputs())
			if (Model == Family.ShadingModel && !Seen.contains(Family.FunctionName))
				Fail(std::format("The selected shading model requires {}.", Family.FunctionName));
	}

	template<typename RootOwner>
	auto MIR::FGraphBuilderImpl::FinishSurface(const RootOwner& Outputs,
		EMaterialDomain Domain, const std::set<EMaterialProperty>* Demanded, std::optional<EMaterialShadingModel> Model)
		-> MIR::FBuildResult
	{
		Result.IR.Domain = Domain;
		const auto& Attributes = *Outputs.GetExpressionInputDescription(EMaterialProperty::MP_MaterialAttributes)->Connection;
		const bool UseAttributes = Outputs.UsesMaterialAttributes();
		if (bValidateAuthoring) BuildAllExpressions();
		if (bValidateAuthoring)
		{
			// Retained wiring must stay structurally valid even when its mode is inactive.
			if (!UseAttributes && Attributes.IsConnected()) ResolveIndex(Attributes);
			if (UseAttributes)
				for (const auto& Field : FMaterialAttributeDefinitionMap::GetDefinitions())
					if (const auto& Link = *Outputs.GetExpressionInputForProperty(Field.Property); Link.IsConnected()) ResolveIndex(Link);
		}
		if ((!Demanded || UseAttributes) && !Attributes.IsConnected() && Attributes.OutputIndex != 0)
		{ Fail("Disconnected material attributes input has an output selector."); return Finish({}); }
		AuthoringCodeHash.UpdateValue(UseAttributes);
		uint32 Aggregate = MIR::InvalidIndex;
		if (UseAttributes && Attributes.IsConnected() && (!Demanded || !Demanded->empty()))
		{
			Aggregate = ResolveIndex(Attributes);
			if (Aggregate != MIR::InvalidIndex && GetNode(Aggregate).ResultType != EMaterialProgramValueType::MaterialAttributes)
				Fail("Aggregate material output requires a Surface expression.");
		}
		for (const auto& Definition : FMaterialAttributeDefinitionMap::GetDefinitions())
		{
			if (Demanded && !Demanded->contains(Definition.Property)) continue;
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
				if (bValidateAuthoring)
				{
					AuthoringCodeHash.UpdateValue(Definition.AttributeID);
					AuthoringCodeHash.UpdateValue(Stored.UseConstant);
					for (float V : Stored.Constant) AuthoringCodeHash.UpdateValue(V);
				}
				if (!UseAttributes)
				{
					if (SupportsMaterialRootConstant(Definition.Property) && Stored.UseConstant) Root.Literal = {Stored.Constant[0], Width > 1 ? Stored.Constant[1] : 0.f,
						Width > 2 ? Stored.Constant[2] : 0.f, Width > 3 ? Stored.Constant[3] : 0.f};
					if (Link.IsConnected()) Index = ResolveIndex(Link);
				}
			}
			if (Aggregate != MIR::InvalidIndex) Index = Attribute(Aggregate, Definition.Property);
			if (Index != MIR::InvalidIndex && MaterialInputAllowsValidCast(
				MIR::FInstruction{MIR::FMakeMaterialAttributes{}}, uint32(Definition.Property)))
				Index = *TryValidCast(Index, Root.Type).GetIndex();
			if (Index == MIR::InvalidIndex || !Result.Diagnostics.empty()) continue;
			const auto Actual = GetNode(Index).GetSemantics();
			const bool Compatible = Definition.Property == EMaterialProperty::MP_WorldPositionOffset
				? IsMaterialWorldPositionOffsetSemantics(Actual)
				: Actual.Type == Definition.Semantics.Type && Actual.Kind == Definition.Semantics.Kind
					&& Actual.Space == Definition.Semantics.Space && MaterialStagesContain(Actual.Stages, Definition.Semantics.Stages);
			if (!Compatible)
			{
				Result.Diagnostics.push_back({.LocationKind = EMaterialProgramDiagnosticLocationKind::SurfaceOutput,
					.LocationIndex = uint32(Definition.Property),
					.Message = Actual.Type != Root.Type
						? std::format("Material output source has an incompatible type. [expected type {}] [actual type {}]", uint8(Root.Type), uint8(Actual.Type))
						: "Material output source has an incompatible evaluation stage, spatial kind, or coordinate space.",
					.AttributeID = Definition.AttributeID});
				break;
			}
			Root.bExpression = true; Root.ExpressionIndex = Index;
		}

		if (Result.Diagnostics.empty()) BuildCustomOutputs(Model);
		return Finish({});
	}

	template<typename RootOwner>
	auto MIR::FGraphBuilderImpl::ValidateSurface(std::span<DMaterialExpression* const> Expressions,
		const RootOwner& Outputs, FXxHash128* OutCodeFingerprint) -> FMaterialProgramValidationResult
	{
		MIR::FGraphBuilderImpl Context(Expressions);
		Context.bValidateAuthoring = true;
		auto Built = Context.FinishSurface(Outputs);
		if (Built && OutCodeFingerprint)
		{
			// A transient edit checkpoint, not shader identity or a persisted encoding.
			// Hash fields individually: no object pointers, aggregate padding, parameter defaults or presentation.
			auto& Hash = Context.AuthoringCodeHash;
			const auto Literal = [&](const FMaterialProgramLiteral& Value) {
				Hash.UpdateValue(Value.X); Hash.UpdateValue(Value.Y);
				Hash.UpdateValue(Value.Z); Hash.UpdateValue(Value.W);
			};
			Hash.UpdateValue(static_cast<uint32>(Built.IR.Nodes.size()));
			for (const auto& Node : Built.IR.Nodes)
			{
				Hash.UpdateValue(MaterialBuildPrivate::EncodeInstruction(Node.Instruction)); Hash.UpdateValue(Node.ResultType);
				Hash.UpdateValue(Node.LegalStages); Hash.UpdateValue(Node.SpatialKind);
				Hash.UpdateValue(Node.CoordinateSpace);
				Hash.UpdateValue(Node.ScalarBroadcastMask);
				Hash.UpdateValue(static_cast<uint32>(Node.Inputs.size()));
				for (const auto Input : Node.Inputs) Hash.UpdateValue(Input);
				const auto Payload = MaterialBuildPrivate::EncodeMaterialInstructionPayload(Node.Instruction);
				Hash.UpdateValue(static_cast<uint32>(Payload.index()));
				if (const auto* Value = std::get_if<FMaterialProgramLiteral>(&Payload)) Literal(*Value);
				else if (const auto* Name = std::get_if<std::string>(&Payload)) Hash.Update(*Name);
				else if (const auto* Read = std::get_if<MIR::FTextureRead>(&Payload)) Hash.UpdateValue(Read->Mode);
				else if (const auto* Read = std::get_if<MIR::FCustomDataRead>(&Payload)) Hash.UpdateValue(Read->Index);
				else if (const auto* Read = std::get_if<MIR::FSceneTextureRead>(&Payload)) { Hash.UpdateValue(Read->SceneTextureId); Hash.UpdateValue(Read->Filter); }
				else if (const auto* Collection = std::get_if<MIR::FCollectionParameter>(&Payload))
				{
					Hash.UpdateValue(Collection->CollectionId);
					Hash.UpdateValue(Collection->ParameterId);
				}
				else if (const auto* Swizzle = std::get_if<MIR::FSwizzle>(&Payload))
				{
					Hash.UpdateValue(Swizzle->Length);
					for (const auto Component : Swizzle->Components) Hash.UpdateValue(Component);
				}
				else if (const auto* Transform = std::get_if<FMaterialTransformPayload>(&Payload))
				{
					Hash.UpdateValue(Transform->Source);
					Hash.UpdateValue(Transform->Destination);
				}
			}
			Hash.UpdateValue(Built.IR.bAggregateAttributes);
			Hash.UpdateValue(Built.IR.AggregateAttributesIndex);
			for (const auto& Input : Built.IR.GetRoots())
			{
				Hash.UpdateValue(Input.AttributeID);
				Hash.UpdateValue(Input.bExpression); Hash.UpdateValue(Input.ExpressionIndex);
				Hash.UpdateValue(Input.Type); Hash.UpdateValue(Input.LegalStages);
				Hash.UpdateValue(Input.SpatialKind); Hash.UpdateValue(Input.CoordinateSpace);
				Literal(Input.Literal);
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
		EMaterialCapturePurpose Purpose, FMaterialShaderSelection& Selection)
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
		if (auto Resolved = ResolveMaterialExpressionDependencies(Material, Environment); !Resolved)
		{
			Result.Diagnostics.push_back({.Message = Resolved.error()});
			return Result;
		}
		std::vector<DMaterialExpression*> Expressions;
		MaterialBuildPrivate::TraceTranslationStep(MaterialBuildPrivate::ETranslationStep::WalkGraph);
		for (const auto& Expression : Owner->GetExpressionCollection().Expressions) Expressions.push_back(Expression.Get());
		const bool ForCompilation = Purpose == EMaterialCapturePurpose::Compilation;
		const auto Properties = Material.GetStaticProperties();
		const auto Domain = Owner->GetDomain();
		if (ForCompilation && !Selection) Selection = ResolveMaterialShaders(Properties, Environment, Domain);
		const auto Demanded = ForCompilation
			? std::optional(GetMaterialCompilationProperties(Properties, Selection->Names)) : std::nullopt;
		std::vector<FMaterialFunctionOwnerStamp> Owners;
		MIR::FGraphBuilderImpl Context(Expressions, {.FindFunction = [&](const DMaterialFunctionInterface& Function)
			-> std::optional<MIR::FFunctionBody> {
			const auto* Concrete = Cast<DMaterialFunction>(&Function);
			if (!Concrete) return std::nullopt;
			Owners.push_back({FObjectKey(const_cast<DMaterialFunction*>(Concrete)), Concrete->GetObjectPath(), Concrete->GetFunctionRevision()});
			return Concrete->GetExpressionBody();
		}, .Quality = Environment.Quality, .FeatureLevel = Environment.FeatureLevel,
			.StaticBools = Environment.StaticBools}, ForCompilation);
		auto Built = Context.FinishSurface(*Owner, Domain, Demanded ? &*Demanded : nullptr,
			ForCompilation ? std::optional{Properties.ShadingModel} : std::nullopt);
		if (!Built)
		{
			Result.Diagnostics = std::move(Built.Diagnostics);
			return Result;
		}
		MIR::FCompilerInput Snapshot{.IR = std::move(Built.IR), .Parameters = std::move(Built.Parameters),
			.Collections = std::move(Built.Collections),
			.StaticProperties = Properties, .Environment = std::move(Environment), .Sources = std::move(Built.Sources)};
		if (Selection) Snapshot.Environment.Dependencies = Selection->Dependencies;
		std::ranges::sort(Owners, {}, &FMaterialFunctionOwnerStamp::AssetPath);
		Result.Snapshot.emplace(FMaterialCompilerSnapshot{std::move(Snapshot), std::move(Owners)});
		return Result;
#endif
	}

	auto SnapshotMaterialCompilerInput(const DMaterialInterface& Material, FMaterialCompilerEnvironment Environment)
		-> FMaterialCompilerSnapshotResult
	{
		FMaterialShaderSelection Selection;
		return SnapshotMaterialCompilerInput(Material, std::move(Environment), Selection);
	}

	auto SnapshotMaterialCompilerInput(const DMaterialInterface& Material, FMaterialCompilerEnvironment Environment,
		FMaterialShaderSelection& Selection) -> FMaterialCompilerSnapshotResult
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
		std::vector<FMaterialCompilerEnvironment::FStaticBoolValue> StaticBools;
		std::unordered_map<FName, FGuid> StaticNames;
		FXxHash128 DependencyHash{};
		std::string Error;
		std::vector<FMaterialFunctionOwnerStamp> Functions;
		std::vector<FCollection> Collections;
		// Captures carry source ordinals for this exact graph generation. Resources own their lifetime.
		mutable std::unordered_map<FMaterialShaderMapId, std::weak_ptr<const FMaterialCachedCompilerInput>> Captures;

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
		MaterialBuildPrivate::TraceTranslationStep(MaterialBuildPrivate::ETranslationStep::UpdateCachedExpressionData);
		auto Data = std::make_shared<FMaterialCachedExpressionData>();
		const auto* RootBody = &GetExpressionCollection();
		std::vector<const FMaterialExpressionCollection*> Pending{RootBody};
		std::set<FGuid> FunctionIds;
		std::set<std::tuple<FGuid, uint32, uint32, FGuid>> CollectionLayouts;
		std::map<FGuid, std::pair<FName, bool>> StaticDeclarations;
		std::unordered_set<DMaterialFunction*> Functions;
		std::unordered_set<DMaterialParameterCollection*> Collections;
		while (!Pending.empty())
		{
			const auto* Body = Pending.back();
			Pending.pop_back();
			for (const auto& Expression : Body->Expressions)
			{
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
#endif

	auto ResolveMaterialExpressionDependencies(const DMaterialInterface& Material, FMaterialCompilerEnvironment& Environment, FMaterialShaderSelection* Selection)
		-> std::expected<void, std::string>
	{
#if DURIN_WITH_EDITORONLY_DATA
		const auto* Owner = FindExpressionOwner(Material);
		if (!Owner) return std::unexpected("Material has no typed expression owner.");
		const auto Summary = Owner->GetCachedExpressionData();
		if (!Summary->Error.empty()) return std::unexpected(Summary->Error);
		Environment.BaseMaterialId = Owner->GetStateId();
		Environment.ExpressionDependencies = Summary->DependencyHash;
		auto& StaticBools = Environment.StaticBools;
		StaticBools = Summary->StaticBools;
		std::vector<const DMaterialInstance*> Instances;
		for (const DMaterialInterface* Layer = &Material; Layer && Layer != Owner; Layer = Layer->GetParent())
			if (const auto* Instance = Cast<DMaterialInstance>(Layer)) Instances.push_back(Instance);
		for (const auto* Instance : Instances | std::views::reverse)
			for (const auto& Override : Instance->GetStaticBoolOverrides())
			{
				if (!Override.bOverride) continue;
				const auto Named = Summary->StaticNames.find(Override.ParameterInfo.Name);
				const auto Found = Override.ParameterInfo.IsGlobal() && Named != Summary->StaticNames.end()
					? std::ranges::find(StaticBools, Named->second, &FMaterialCompilerEnvironment::FStaticBoolValue::DeclarationId)
					: StaticBools.end();
				if (Found == StaticBools.end())
				{
					return std::unexpected("A static bool override does not match a root declaration.");
				}
				Found->Value = Override.Value;
			}
		if (Selection && !*Selection) *Selection = ResolveMaterialShaders(Material.GetStaticProperties(), Environment, Owner->GetDomain());
		return {};
#else
		return std::unexpected("Material has no typed expression owner.");
#endif
	}

	auto FMaterialCachedCompilerInput::MatchesExpressionData(const DMaterialInterface& Material) const -> bool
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

	auto MaterialBuildPrivate::ClearCachedExpressionSourcesForTests(const DMaterial& Material, FMaterialShaderMapId Id) -> bool
	{
#if DURIN_WITH_EDITORONLY_DATA
		return Material.GetCachedExpressionData()->ExpressionSources.erase(Id) != 0;
#else
		return false;
#endif
	}

	auto ResolveMaterialExpressionSources(const DMaterialInterface& Material, const FMaterialShaderMap& Map)
		-> std::vector<MIR::FSource>
	{
		std::vector<MIR::FSource> Sources;
#if DURIN_WITH_EDITORONLY_DATA
		const auto* Base = FindExpressionOwner(Material);
		if (!Base || !Map.DebugData) return Sources;
		const auto& Translation = Map.DebugData->Translation;
		const auto Summary = Base->GetCachedExpressionData();
		auto& Cache = Summary->ExpressionSources;
		auto It = Cache.find(Map.ShaderMapId);
		if (It == Cache.end())
		{
			if (Translation.Sources.empty()) return Sources;
			FMaterialCompilerEnvironment Environment;
			FMaterialShaderSelection Selection;
			if (!BuildMaterialCompilerEnvironment(Environment, Material, {Map.Quality, Map.FeatureLevel}, {}, Selection)
				|| !ResolveMaterialExpressionDependencies(Material, Environment, &Selection)
				|| BuildAuthoredShaderMapId(Environment, Material.GetStaticProperties(), *Selection) != Map.ShaderMapId)
				return Sources;
			auto Snapshot = SnapshotMaterialCompilerInput(Material, std::move(Environment), Selection);
			if (!Snapshot) return Sources;
			It = Cache.emplace(Map.ShaderMapId, std::move(Snapshot.Snapshot->Input.Sources)).first;
		}
		if (Translation.Sources.empty()) return It->second;
		for (const auto& Index : Translation.Sources)
		{
			if (Index.Ordinal >= It->second.size()) return {};
			auto& Source = Sources.emplace_back(It->second[Index.Ordinal]);
			Source.ExpressionIndex = Index.ExpressionIndex;
		}
#endif
		return Sources;
	}

	auto FindCapturedMaterialInput(const DMaterialInterface& Material, FMaterialShaderMapId Id) -> std::shared_ptr<const FMaterialCachedCompilerInput>
	{
#if DURIN_WITH_EDITORONLY_DATA
		if (const auto* Base = FindExpressionOwner(Material))
		{
			const auto Summary = Base->GetCachedExpressionData();
			const auto Found = Summary->Captures.find(Id);
			if (Found != Summary->Captures.end())
				if (auto Capture = Found->second.lock()) return Capture;
		}
#endif
		return {};
	}

	auto CaptureMaterialCompilerInput(const DMaterialInterface& Material, FMaterialShaderMapId Id,
		FMaterialCompilerEnvironment Environment, FMaterialShaderSelection& Selection,
		std::vector<FMaterialProgramDiagnostic>& Diagnostics) -> std::shared_ptr<const FMaterialCachedCompilerInput>
	{
#if DURIN_WITH_EDITORONLY_DATA
		const auto* Base = FindExpressionOwner(Material);
		if (!Base) { Diagnostics.push_back({.Message = "Material has no typed expression owner."}); return {}; }
		auto Snapshot = SnapshotMaterialCompilerInput(Material, std::move(Environment), Selection);
		if (!Snapshot) { Diagnostics = std::move(Snapshot.Diagnostics); return {}; }
		auto Input = std::make_shared<const MIR::FCompilerInput>(std::move(Snapshot.Snapshot->Input));
		auto Encoded = MaterialBuildPrivate::CaptureTranslationInput(*Input, Selection->Names);
		if (!Encoded) { Diagnostics.push_back({.Message = "Material translation input could not be encoded."}); return {}; }
		const auto Summary = Base->GetCachedExpressionData();
		auto Cached = std::make_shared<const FMaterialCachedCompilerInput>(FMaterialCachedCompilerInput{
			Summary, std::move(Input), std::move(Encoded)});
		std::erase_if(Summary->Captures, [](const auto& Pair) { return Pair.second.expired(); });
		Summary->Captures.insert_or_assign(Id, Cached);
		Summary->ExpressionSources.insert_or_assign(Id, Cached->Input->Sources);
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
			const auto* Owner = Cast<DMaterialFunctionInterface>(ResolveObjectKey(Stamp.Owner));
			if (!IsValid(Owner) || Owner->GetFunctionRevision() != Stamp.Revision || Owner->GetObjectPath() != Stamp.AssetPath) return false;
		}
		return true;
	}

	auto DMaterialInterface::GetParameterReachability() const
		-> std::shared_ptr<const FMaterialParameterReachability>
	{
		check(IsInGameThread());
		if (IsDynamicInstance() || GetAssetRuntimeConfiguration().RequiresCookedPayload())
		{
			const auto Program = GetAcceptedCompiledProgram();
			if (Program && ParameterReachability && ParameterReachabilityCookedProgram.lock() == Program)
				return ParameterReachability;
			auto Result = std::make_shared<FMaterialParameterReachability>();
			if (!Program)
			{
				Result->Validation.Diagnostics.push_back({.Message = "Material has no accepted compiled program."});
				return Result;
			}
			for (const auto& Info : Program->FieldParameters)
				Result->ParameterNames.insert(Info.Name);
			Result->Validation.bSucceeded = true;
			ParameterReachabilityProgramRevision = 0;
			ParameterReachabilityFunctionOwners.clear();
			ParameterReachabilityCookedProgram = Program;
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
		const auto* Root = Cast<DMaterial>(ResolveObjectKey(Properties.Root));
		// Structural reachability is independent of instance values and static properties.
		// Store it on the graph owner so all instances share the same analysis.
		if (Root != this) return Root->GetParameterReachability();
		const auto Revision = Root->GetMaterialProgramRevision();
		if (ParameterReachability && ParameterReachabilityProgramRevision == Revision
			&& AreMaterialFunctionOwnersCurrent(ParameterReachabilityFunctionOwners)) return ParameterReachability;

		auto Result = std::make_shared<FMaterialParameterReachability>();
		FMaterialShaderSelection Selection;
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
		ParameterReachabilityCookedProgram.reset();
		ParameterReachabilityProgramRevision = Revision;
		ParameterReachabilityFunctionOwners = std::move(Capture.Snapshot->FunctionOwners);
		ParameterReachability = Result;
		return Result;
	}
}
