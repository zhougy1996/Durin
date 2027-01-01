#include "Profiling/Profiling.h"
#include "Texture/Texture.h"
#include "DObject/ObjectDelegates.h"
#include "MaterialExpressionOwnership.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialExpressionFunctionCall.h"
#include "Materials/MaterialExpression.h"
#include "Materials/MaterialUpdateContext.h"
#include "Materials/Material.h"
#include "Materials/MaterialGraphChanges.h"
#include "MaterialCachedData.h"
#include "Materials/MaterialCustomVersion.h"
#include "Logging/LogMacros.h"
#include "Hash/XxHash.h"

#include "Asset/Load.h"
#include "Materials/MaterialCompileLifecycle.h"
#include "Materials/MaterialFunction.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Materials/MaterialRenderTypes.h"
#include "Asset/Asset.h"
#include "DObject/Property.h"
#include "DObject/Archive.h"
#include "DObject/PackageFormat.h"
#include "DObject/Class.h"
#include "DObject/Package.h"
#include "Modules/ModuleManager.h"
#include "Templates/GuardValue.h"

namespace Durin
{
	namespace
	{
#if DURIN_WITH_EDITORONLY_DATA
		thread_local const DPackage* MaterialWorkingPackage = nullptr;
#endif
	}

	DMaterialEditorOnlyData::DMaterialEditorOnlyData(const FObjectInitializer& Initializer)
		: Super(Initializer) {}

	DMaterial::DMaterial(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
		, StateId(IsTemplateConstructionPurpose(ObjectInitializer.Purpose)
			|| ObjectInitializer.Purpose == EObjectConstructionPurpose::AssetLoad ? FGuid{} : FGuid::NewGuid())
		, CachedExpressionData(std::make_shared<FMaterialCachedExpressionData>())
	{}

#if DURIN_WITH_EDITORONLY_DATA
	auto GetMaterialGraphChanged(DObject& Owner) -> FOnMaterialGraphChanged&
	{
		if (auto* Material = Cast<DMaterial>(&Owner)) return Material->OnGraphChanged();
		auto* Function = Cast<DMaterialFunction>(&Owner);
		check(Function);
		return Function->OnGraphChanged();
	}

	auto DMaterial::AdvanceAuthoredRevision() -> void
	{
		StateId = FGuid::NewGuid();
		FMaterialUpdateContext::Update(*this, FMaterialUpdateContext::EChange::Source);
	}

	auto DMaterial::DuplicateForEditing(DPackage& WorkingPackage) const -> std::expected<DMaterial*, std::string>
	{
		const TGuardValue WorkingCopyScope(MaterialWorkingPackage, static_cast<const DPackage*>(&WorkingPackage));
		const auto Copy = StaticDuplicateObjectEx({.SourceObject = this, .DestOuter = &WorkingPackage,
			.DestName = GetFName(), .ApplyFlags = EObjectFlags::Transient});
		if (!Copy) return std::unexpected(ToString(Copy.error()));
		auto* Preview = static_cast<DMaterial*>(*Copy);
		Preview->bIsPreviewMaterial = true;
		return Preview;
	}

	auto DMaterial::GetMaterialGraphPresentation() const -> FMaterialGraphPresentation
	{
		return Private::CollectExpressionLayout(GetExpressionCollection());
	}

	auto DMaterial::SetMaterialGraphPresentation(
		const FMaterialGraphPresentation& InPresentation, std::optional<std::pair<int32, int32>> RootPosition) -> void
	{
		const bool bMoved = Private::ApplyExpressionLayout(GetExpressionCollection(), InPresentation);
		if (!bMoved && (!RootPosition || *RootPosition == GetRootPosition())) return;
		if (RootPosition) std::tie(EditorX, EditorY) = *RootPosition;
		MarkPackageDirty();
		GraphChanged.Broadcast(EMaterialGraphChange::Layout);
	}
#endif

	auto DMaterial::GetParameterDefinitions() const -> std::span<const FMaterialParameterMetadata>
	{
		return CachedExpressionData->Parameters;
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterial::SetMaterialConfiguration(const FMaterialConfiguration& Configuration) -> FMaterialProgramValidationResult
	{
		auto Properties = Configuration.Properties;
		if (const auto Valid = ValidateMaterialConfiguration(Configuration.Domain, Properties); !Valid)
			return {.Diagnostics = {{.Message = Valid.error()}}};
		Properties.GeometryUsage &= uint8(~4u);
		const FMaterialConfiguration Previous{Domain, StaticProperties};
		if (Domain == Configuration.Domain && StaticProperties == Properties) return {.bSucceeded = true};
		Domain = Configuration.Domain;
		StaticProperties = Properties;
		PublishMaterialEdit(Previous);
		return {.bSucceeded = true};
	}

	auto DMaterial::PublishMaterialEdit(const FMaterialConfiguration& Previous, bool bGraphCodeChanged) -> void
	{
		const bool bDomainChanged = Previous.Domain != Domain;
		const bool bConfigurationChanged = bDomainChanged || Previous.Properties != StaticProperties;
		const bool bShaderChanged = bGraphCodeChanged || bDomainChanged
			|| CanonicalizeMaterialShaderProperties(Previous.Properties) != CanonicalizeMaterialShaderProperties(StaticProperties);
		PublishedConfiguration = {Domain, StaticProperties};
		if (bGraphCodeChanged) StateId = FGuid::NewGuid();
		if (bConfigurationChanged) MarkPackageDirty();
		using EChange = FMaterialUpdateContext::EChange;
		if (bDomainChanged || bGraphCodeChanged)
			FMaterialUpdateContext::Update(*this, EChange::Source);
		else if (bConfigurationChanged)
			FMaterialUpdateContext::Update(*this, bShaderChanged ? EChange::StaticParameters : EChange::InheritedProperties);
		GraphChanged.Broadcast(EMaterialGraphChange::Graph);
	}

	auto DMaterial::SetStaticProperties(const FMaterialStaticProperties& Properties) -> std::expected<void, std::string>
	{
		const auto Result = SetMaterialConfiguration({Domain, Properties});
		if (!Result) return std::unexpected(Result.Diagnostics.front().Message);
		return {};
	}

	auto DMaterial::SetScalarParameterValue(FName Name, float Value) -> std::expected<void, std::string>
	{
		return SetParameterValueByInfo({.Name = Name}, FMaterialParameterValue::MakeScalar(Value));
	}

	auto DMaterial::SetVector2ParameterValue(FName Name, const FVector2& Value) -> std::expected<void, std::string>
	{
		return SetParameterValueByInfo({.Name = Name}, FMaterialParameterValue::MakeVector4(FVector4(Value, 0, 0)));
	}

	auto DMaterial::SetVectorParameterValue(FName Name, const FVector3& Value) -> std::expected<void, std::string>
	{
		return SetParameterValueByInfo({.Name = Name}, FMaterialParameterValue::MakeVector4(FVector4(Value, 0)));
	}

	auto DMaterial::SetTextureParameterValue(FName Name, DTexture* Value) -> std::expected<void, std::string>
	{
		const auto* Definition = FindParameterDefinition(EMaterialParameterType::Texture, Name);
		if (!Definition) return std::unexpected("Material parameter does not exist: " + Name.ToString());
		auto Candidate = Definition->Value;
		Candidate.GetTexture().Texture = Value;
		return SetParameterValueByInfo(Definition->GetParameterInfo(), Candidate);
	}

	auto DMaterial::SetParameterValueEditorOnly(const FName& ParameterName, const FMaterialParameterMetadata& Meta) -> bool
	{
		return SetParameterValueByInfo({.Name = ParameterName}, Meta.Value).has_value();
	}

	auto DMaterial::SetParameterValueByInfo(const FMaterialParameterInfo& Info, const FMaterialParameterValue& Value) -> std::expected<void, std::string>
	{
		auto Entry = std::ranges::find(CachedExpressionData->Parameters, FMaterialParameterKey{Value.GetType(), Info.Name}, &FMaterialParameterMetadata::GetKey);
		if (Entry == CachedExpressionData->Parameters.end() || !Info.IsGlobal())
			return std::unexpected("Material parameter does not exist: " + Info.Name.ToString());
		if (GetAssetRuntimeConfiguration().RequiresCookedPayload()) return std::unexpected("Editing material parameter defaults requires authored data.");
		if (!Entry->Value.HasSameType(Value)) return std::unexpected("Material parameter value has an incompatible texture dimension or type.");
		auto Definition = *Entry;
		Definition.Value = Value;
		const auto Validation = ValidateMaterialParameterDefinitions(std::span(&Definition, 1), true);
		if (!Validation) return std::unexpected(std::format("{} [parameter {}]", GetMaterialParameterErrorText(Validation.Error), Validation.ParameterId.ToString()));
		const auto& Local = CachedExpressionData->LocalExpressions[Entry - CachedExpressionData->Parameters.begin()];
		if (Local.empty()) return std::unexpected("Edit the declaring function or use a material instance override.");
		if (Entry->Value == Value) return {};
		const auto& Expressions = GetExpressionCollection().Expressions;
		// Capture every local node before changing any of the shared defaults.
		if (GUndo)
			for (const auto Index : Local)
			{
				Expressions[Index]->SetFlags(EObjectFlags::Transactional);
				(void)Expressions[Index]->Modify(false);
			}
		const FMaterialParameterMetadata Meta{.Value = Value};
		for (const auto Index : Local)
		{
			const bool bMatched = Expressions[Index]->SetParameterValue(Definition.Name, Meta);
			require(bMatched);
		}
		*Entry = std::move(Definition);
		MarkPackageDirty();
		if (Value.GetType() == EMaterialParameterType::StaticSwitch)
			FMaterialUpdateContext::Update(*this, FMaterialUpdateContext::EChange::StaticParameters);
		else
			UpdateMaterialParameter(Entry->GetKey(), &Entry->Value);
		GraphChanged.Broadcast(EMaterialGraphChange::Graph);
		NotifyObjectPropertyChanged(*this, {});
		return {};
	}
#endif

	auto DMaterial::Serialize(FStructuredArchive::FRecord& Record) -> void
	{
		auto& Ar = Record.GetArchive();
		if (!FMaterialGraphVersion::Serialize(Ar) || !FMaterialOutputVersion::Serialize(Ar)) return;
		Super::Serialize(Record);
		if (Ar.IsLoading() && Domain == EMaterialDomain::PostProcess)
		{
			if (const auto* Version = Ar.GetVersionContext().FindCustom(FMaterialOutputVersion::Guid))
			{
				if (Version->Version == FMaterialOutputVersion::EditorOnlyRoots)
					StaticProperties.BlendableLocation = EBlendableLocation::BL_SceneColorBeforeBloom;
				if (Version->Version <= FMaterialOutputVersion::BlendableProperties)
					StaticProperties.bIsBlendable = false;
			}
		}
		if (!Ar.IsError() && !IsTemplateObject() && Ar.IsSaving() && Ar.GetPurpose() == EArchivePurpose::AuthoredPackage)
		{
			const auto Validation = ValidateLoadedObjectGraph({});
			if (!Validation)
			{
				if (auto* ObjectArchive = dynamic_cast<FObjectArchive*>(&Ar)) ObjectArchive->FailValidation(Validation.error());
				else Ar.Fail(EArchiveFailureCode::InvalidData, ToString(Validation.error()));
			}
		}
	}

	auto DMaterial::AddReferencedObjects(FReferenceCollector& Collector) -> void
	{
		Super::AddReferencedObjects(Collector);
		for (auto& Definition : CachedExpressionData->Parameters) Definition.Value.AddReferencedObjects(Collector);
	}

	auto DMaterial::SerializeCooked(FStructuredArchive::FRecord& Record) -> void
	{
		auto& Ar = Record.GetArchive();
		std::vector<FMaterialParameterMetadata> Serialized;
#if DURIN_WITH_EDITOR
		if (Ar.IsSaving() && !GetAssetRuntimeConfiguration().RequiresCookedPayload()
			&& (!GetEditorOnlyData() || GetCachedExpressionData()->Error))
		{
			Ar.Fail(EArchiveFailureCode::InvalidData, "Cannot Cook an invalid material graph.");
			return;
		}
#endif
		Super::SerializeCooked(Record);
		if (Ar.IsError()) return;
		for (const auto Type : {EMaterialParameterType::Scalar, EMaterialParameterType::Vector2,
			EMaterialParameterType::Vector, EMaterialParameterType::Vector4, EMaterialParameterType::Texture,
			EMaterialParameterType::StaticSwitch})
		{
			std::vector<FMaterialParameterMetadata> Values;
#if DURIN_WITH_EDITOR
			if (Ar.IsSaving())
			{
				for (const auto& Definition : CachedExpressionData->Parameters)
					if (Definition.GetType() == Type) Values.push_back(Definition);
				std::ranges::sort(Values, {}, [](const auto& Definition) { return StringUtils::FoldAscii(Definition.Name.ToString()); });
			}
#endif
			const FName RecordName(std::format("Durin::CookedMaterialParameter{}", static_cast<uint32>(Type)));
			SerializeSequenceField(Record, {FName("Durin::DMaterial"),
				FName(std::format("TypedParameters{}", static_cast<uint32>(Type))),
				FPropertyTypeName::Array(FPropertyTypeName::Struct(RecordName))},
				Values, ObjectPackage::DastMaximumContainerElements, [&](FStructuredArchive::FRecord& Item, FMaterialParameterMetadata& Definition) {
					auto& Inner = Item.GetArchive();
					auto Member = [&](const char* Name, auto& Value, FPropertyTypeName LogicalType) {
						SerializeField(Item, {RecordName, FName(Name), std::move(LogicalType)}, Value);
					};
					Member("Name", Definition.Name, FPropertyTypeName::TryIntern(Durin::EPropertyTypeKind::Name));
					if (Type == EMaterialParameterType::StaticSwitch)
					{
						uint8 Enabled = Inner.IsSaving() && Definition.Value.GetStaticSwitch();
						Member("Value", Enabled, FPropertyTypeName::Scalar<uint8>());
						if (Enabled > 1) Inner.Fail(EArchiveFailureCode::InvalidData, "Invalid static switch default.");
						if (Inner.IsLoading()) Definition.Value = FMaterialParameterValue::MakeStaticSwitch(Enabled != 0);
						return;
					}
					{
						VisitField(Item, {RecordName, FName("DisplayName"), FPropertyTypeName::TryIntern(Durin::EPropertyTypeKind::String)},
							[&](auto& Slot) { Slot.SerializeString(Definition.DisplayName, MaterialMaxParameterTextBytes); });
					}
					Member("GroupName", Definition.GroupName, FPropertyTypeName::TryIntern(Durin::EPropertyTypeKind::Name));
					Member("SortOrder", Definition.SortOrder, FPropertyTypeName::Scalar<int32>());
					Member("Presentation", Definition.Presentation, FPropertyTypeName::Enum(FName("Durin::EMaterialParameterPresentation"), Durin::EPropertyTypeKind::U8));
					if (Inner.IsLoading())
					{
						switch (Type)
						{
						case EMaterialParameterType::Scalar: Definition.Value = FMaterialParameterValue::MakeScalar(0); break;
						case EMaterialParameterType::Vector2: Definition.Value = FMaterialParameterValue::MakeVector2(FVector2(0)); break;
						case EMaterialParameterType::Vector: Definition.Value = FMaterialParameterValue::MakeVector(FVector3(0)); break;
						case EMaterialParameterType::Vector4: Definition.Value = FMaterialParameterValue::MakeVector4(FVector4(0)); break;
						case EMaterialParameterType::Texture: Definition.Value = FMaterialParameterValue::MakeTexture(nullptr); break;
						}
					}
					switch (Type)
					{
					case EMaterialParameterType::Scalar:
						Member("Value", Definition.Value.GetScalar(), FPropertyTypeName::Scalar<float>());
						Member("HasRange", Definition.bHasRange, FPropertyTypeName::Scalar<uint8>());
						Member("Minimum", Definition.MinimumValue, FPropertyTypeName::Scalar<float>());
						Member("Maximum", Definition.MaximumValue, FPropertyTypeName::Scalar<float>());
						break;
					case EMaterialParameterType::Vector2:
						Member("X", Definition.Value.GetVector2().x, FPropertyTypeName::Scalar<double>());
						Member("Y", Definition.Value.GetVector2().y, FPropertyTypeName::Scalar<double>());
						break;
					case EMaterialParameterType::Vector:
						Member("X", Definition.Value.GetVector().x, FPropertyTypeName::Scalar<double>());
						Member("Y", Definition.Value.GetVector().y, FPropertyTypeName::Scalar<double>());
						Member("Z", Definition.Value.GetVector().z, FPropertyTypeName::Scalar<double>());
						break;
					case EMaterialParameterType::Vector4:
						Member("X", Definition.Value.GetVector4().x, FPropertyTypeName::Scalar<double>());
						Member("Y", Definition.Value.GetVector4().y, FPropertyTypeName::Scalar<double>());
						Member("Z", Definition.Value.GetVector4().z, FPropertyTypeName::Scalar<double>());
						Member("W", Definition.Value.GetVector4().w, FPropertyTypeName::Scalar<double>());
						break;
					case EMaterialParameterType::Texture:
					{
						auto& Texture = Definition.Value.GetTexture();
						{
							DObject* Object = Texture.Texture.Get();
							SerializeField(Item, {RecordName, FName("Texture"), FPropertyTypeName::Object(FName("Durin::DTexture"))}, Object);
							if (Object && !Object->IsA(DTexture::StaticClass())) Inner.Fail(EArchiveFailureCode::InvalidData, "Cooked texture parameter has a non-texture reference.");
							Texture.Texture = Cast<DTexture>(Object);
						}
						Member("SamplerSource", Texture.SamplerSource, FPropertyTypeName::Enum(FName("Durin::ESamplerSourceMode"), Durin::EPropertyTypeKind::U8));
						Member("Dimension", Texture.Dimension, FPropertyTypeName::Enum(FName("Durin::EMaterialTextureDimension"), Durin::EPropertyTypeKind::U8));
						Member("Fallback", Texture.TextureFallback, FPropertyTypeName::Enum(FName("Durin::EMaterialTextureFallback"), Durin::EPropertyTypeKind::U8));
						Member("Usage", Definition.TextureUsage, FPropertyTypeName::Enum(FName("Durin::ETextureUsage"), Durin::EPropertyTypeKind::U8));
						break;
					}
					}
				});
			if (Ar.IsError()) return;
			if (Ar.IsLoading()) Serialized.append_range(Values);
		}
		if (Ar.IsLoading() && !ValidateMaterialParameterDefinitions(Serialized, false))
			Ar.Fail(EArchiveFailureCode::InvalidData, "Invalid generated cooked material parameter schema.");
		else if (Ar.IsLoading()) CachedExpressionData->Parameters = std::move(Serialized);
	}

	auto DMaterial::PostLoad() -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("DMaterial.PostLoad");
		Super::PostLoad();
		StaticProperties.GeometryUsage &= uint8(~4u);
#if DURIN_WITH_EDITORONLY_DATA
		PublishedConfiguration = {Domain, StaticProperties};
#endif
		if (const auto Validation = ValidateMaterialStaticProperties(StaticProperties); !Validation)
		{
			DURIN_ERROR("PostLoad '{}': {}", GetObjectPath(), Validation.error());
			return;
		}
		if (GetAssetRuntimeConfiguration().RequiresCookedPayload())
		{
			CacheResourceShadersForRendering();
			return;
		}
#if DURIN_WITH_EDITORONLY_DATA
		// An editor working copy starts with the source's exact stored call bindings.
		if (GetConstructionPurpose() != EObjectConstructionPurpose::Duplication || !HasAnyObjectFlags(EObjectFlags::Transient))
			for (const auto& Expression : GetEditorOnlyData()->ExpressionCollection.Expressions)
				if (auto* Call = Cast<DMaterialExpressionFunctionCall>(Expression.Get())) Call->RefreshFunctionBindings();
		CachedExpressionData = RebuildCachedExpressionData();
		if (CachedExpressionData->Error) return;
		// The editor submits the first preview after the working graph is ready.
		if (!MaterialWorkingPackage || GetOuter() != MaterialWorkingPackage) RequestMaterialRecompile(*this);
		GraphChanged.Broadcast(EMaterialGraphChange::Graph);
#else
		DURIN_ERROR("PostLoad '{}': authored materials require editor-only data support.", GetObjectPath());
#endif
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DMaterial::PostEditChangeProperty(
		const FPropertyChangedEvent& Event) -> void
	{
		const auto Name = Event.MemberProperty ? Event.MemberProperty->NamePrivate : NAME_None;
		const bool bParameterDefault = Name == FName("DefaultValue");
		const bool bGraphChanged = bParameterDefault || Name == FName("ExpressionCollection");
		const bool bConfigurationChanged = Name == FName("Domain") || Name == FName("StaticProperties");
		if (!bGraphChanged && !bConfigurationChanged)
		{
			Super::PostEditChangeProperty(Event);
			if (Event.MemberProperty) GraphChanged.Broadcast(EMaterialGraphChange::Graph);
			return;
		}
		// PostEditUndo refreshes the graph after all transaction records have loaded.
		if (Event.Origin == EPropertyChangeOrigin::Undo || Event.Origin == EPropertyChangeOrigin::Redo) return;
		DObject::PostEditChangeProperty(Event);
		// Property handles send a final notification even when release does not change the value.
		const bool bInteractive = (Event.ChangeType & EPropertyChangeType::Interactive) != 0;
		if (bInteractive && bConfigurationChanged) return;
		if (bGraphChanged)
		{
			auto Data = RebuildCachedExpressionData();
			if (bParameterDefault && !Data->Error && !CachedExpressionData->Error && CachedExpressionData->IsCurrent())
				CachedExpressionData->Parameters = std::move(Data->Parameters);
			else CachedExpressionData = std::move(Data);
			if (bInteractive || bParameterDefault)
			{
				RebindMaterialParameters();
				if (!bInteractive) CommitParameterEdits();
				GraphChanged.Broadcast(EMaterialGraphChange::Graph);
				return;
			}
		}
		PublishMaterialEdit(PublishedConfiguration, bGraphChanged);
	}
#endif
}
