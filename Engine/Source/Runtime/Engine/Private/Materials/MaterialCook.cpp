#include "Shader/ShaderCompilerCore.h"
#include "Materials/Material.h"
#include "Materials/MaterialShaderMap.h"
#include "Materials/MaterialCompilationConfiguration.h"
#include "Shader/ShaderCompilingManager.h"
#include "MaterialTranslatedProgram.h"
#include "DObject/ObjectKey.h"

#include "Asset/Asset.h"
#include "Asset/CookedPreparation.h"
#include "Asset/Cook.h"
#include "Serialization/BinaryFormat.h"
#include "Asset/CookDependencies.h"
#include "Asset/Load.h"
#include "DObject/Package.h"
#include "DObject/Property.h"
#include "MaterialCookedProgram.h"
#if DURIN_WITH_EDITOR
#include "TargetPlatform.h"
#endif

namespace Durin
{
#if DURIN_WITH_EDITOR
	auto FShaderCompilingManager::BeginMaterialCook(MIR::FCompilerInput Input, FMaterialShaderMapId Id,
		FMaterialShaderMapLayoutPtr Layout) -> std::shared_ptr<FMaterialResource>
	{
		const auto& Env = Input.Environment;
		const auto Backend = IsMetalShaderTarget(Env.Target) ? ERHIBackend::Metal : ERHIBackend::Vulkan;
		auto Resource = std::make_shared<FMaterialResource>(FMaterialCompilationConfiguration{Env.FeatureLevel, Env.Quality, Backend});
		auto Capture = std::make_shared<const FMaterialGraphCapture>(std::move(Input), Env, *Layout);
		Resource->BeginCompileShaderMap(std::move(Capture), std::move(Input.Environment), nullptr, std::move(Layout), Id);
		return Resource;
	}

	auto DMaterialInterface::BeginMaterialCookPreparation(FCookedPlatformData& Preparation) -> void
	{
		const auto Target = Preparation.GetPlatform();
		if (!Target) { Preparation.Result = {EObjectCookError::InvalidInput, "Material Cook target or configuration is unsupported."}; return; }
		const auto Count = std::size(SupportedMaterialFeatureLevels) * std::size(SupportedMaterialQualityLevels);
		if (!Preparation.ReserveWorkingSet(Count * 64ull * 1024 * 1024)) return;

		struct FMaterialCookWork
		{
			std::vector<std::shared_ptr<FMaterialResource>> Resources;
			// A canceled batch drains only tasks that lost their last consumer.
			std::vector<uint64> Draining;

			auto Cancel() -> void
			{
				auto& Manager = FShaderCompilingManager::Get();
				for (const auto& Resource : Resources)
					if (const auto Id = Manager.RemoveCompilingDependency(Resource)) Draining.push_back(Id);
			}
		};
		auto Work = std::make_shared<FMaterialCookWork>();
		Work->Resources.reserve(Count);
		Preparation.CancelWork = [Work] { Work->Cancel(); };
		Preparation.WaitWork = [Work] {
			for (const auto Id : Work->Draining) FShaderCompilingManager::Get().FinishCompilation(Id);
		};
		Preparation.PollWork = [Work, &Preparation, Platform = Preparation.GetTargetPlatform()] {
			auto& Manager = FShaderCompilingManager::Get();
			if (Preparation.Result && !Preparation.CheckCancellation())
			{
				bool Pending = false;
				for (const auto& Resource : Work->Resources)
				{
					const auto Id = Resource->GetGameThreadCompilingShaderMapId();
					if (Id && Manager.IsCompiling(Id)) { Pending = true; continue; }
					if (Id) Resource->FinishCompilation();
					if (!Resource->GetGameThreadShaderMap())
					{
						Preparation.Result = {EObjectCookError::Preparation,
							FormatMaterialProgramDiagnostics(Resource->GetCompileDiagnostics(), "Material Cook compilation failed.")};
						Work->Cancel();
						break;
					}
				}
				if (Pending && Preparation.Result) return false;
			}
			if (!Preparation.Result || Preparation.CheckCancellation())
			{
				for (const auto Id : Work->Draining)
					if (Manager.IsCompiling(Id)) return false;
				Manager.CleanupFinishedShaderMaps();
				return true;
			}
			FByteBuffer Bytes;
			const auto Encoded = EncodeMaterialCookedMaps(Work->Resources, Platform, Bytes);
			if (!Encoded) { Preparation.Result = {EObjectCookError::Preparation, Encoded.error()}; return true; }
			auto Bulk = FBulkData::TryCreateDetached(Bytes);
			if (!Bulk) { Preparation.Result = {EObjectCookError::Preparation, FormatBulkDataError(Bulk.error())}; return true; }
			Preparation.Primary = std::move(*Bulk);
			for (const auto& Resource : Work->Resources)
				for (const auto& Shader : Resource->GetGameThreadShaderMap()->CompiledShaders)
					Preparation.MaterialShaderCode.try_emplace(Shader.Stage.GetCodeHash(), Shader.Stage.GetCode());
			return true;
		};

		const auto ShaderTarget = Target->GetCookedShaderTarget();
		const auto Backend = IsMetalShaderTarget(ShaderTarget) ? ERHIBackend::Metal : ERHIBackend::Vulkan;
		for (auto Level : SupportedMaterialFeatureLevels)
		{
			for (auto Quality : SupportedMaterialQualityLevels)
			{
				if (Preparation.CheckCancellation()) return;
				const FMaterialCompilationConfiguration Configuration{Level, Quality, Backend};
				FMaterialCompilerEnvironment Environment;
				FMaterialShaderMapLayoutPtr Selection;
				const auto Built = BuildMaterialShaderMapId(Environment, *this, Configuration, Selection, ShaderTarget);
				if (!Built)
				{
					Preparation.Result = {EObjectCookError::Preparation, Built.error()};
					Work->Cancel();
					return;
				}
				auto Snapshot = SnapshotMaterialCompilerInput(*this, std::move(Environment), Selection);
				if (!Snapshot)
				{
					Preparation.Result = {EObjectCookError::Preparation, FormatMaterialProgramDiagnostics(Snapshot.Diagnostics, "Material Cook snapshot failed.")};
					Work->Cancel();
					return;
				}
				auto& Resource = Work->Resources.emplace_back(FShaderCompilingManager::BeginMaterialCook(
					std::move(Snapshot.Snapshot->Input), *Built, std::move(Selection)));
				if (Resource->GetCompileStatus().State == EMaterialCompileState::Failed)
				{
					Preparation.Result = {EObjectCookError::Preparation,
						FormatMaterialProgramDiagnostics(Resource->GetCompileDiagnostics(), "Material Cook submission failed.")};
					Work->Cancel();
					return;
				}
			}
		}

		struct FOwnerStamp { FObjectKey Owner; uint64 Authored; };
		std::vector<FOwnerStamp> Owners;
		for (const DMaterialInterface* Owner = this; Owner; Owner = Owner->GetParent()) {
			const auto Revision = Owner->GetMaterialContentRevision();
			Owners.push_back({FObjectKey(Owner), Revision});
		}
		const auto* Base = Cast<DMaterial>(Owners.back().Owner.ResolveObjectPtr());
		check(Base);
		Preparation.ValidatePreparedInputs = [Summary = Base->GetCachedExpressionData(), Owners = std::move(Owners), ShaderRevision = GetShaderReloadGeneration()] {
			if (ShaderRevision != GetShaderReloadGeneration()) return false;
			const auto* Root = Cast<DMaterial>(Owners.back().Owner.ResolveObjectPtr());
			if (!Root || Summary != Root->GetCachedExpressionData()) return false;
			for (const auto& Stamp : Owners) {
				const auto* Owner = Cast<DMaterialInterface>(Stamp.Owner.ResolveObjectPtr());
				if (!Owner) return false;
				const auto Revision = Owner->GetMaterialContentRevision();
				if (Stamp.Authored != Revision) return false;
			}
			return true;
		};
	}
#endif

	auto DMaterialInterface::OnCookEvent(ECookEvent Event, FObjectCookContext& Context) const -> void
	{
		Super::OnCookEvent(Event, Context);
		if (Event != ECookEvent::PlatformCookDependencies || !Context.bCooking || !Context.Result
			|| !OwnsShaderPermutation() || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
#if DURIN_WITH_EDITOR
		const auto Platform = ParseTargetPlatform(Context.Target.Platform);
		const auto* Target = Platform ? ResolveTargetPlatform(*Platform) : nullptr;
		if (!Target)
		{
			Context.Result = {EObjectCookError::InvalidInput, "Unsupported material Cook target."};
			return;
		}
		// Package dependencies cover the authored graph and parent overrides. Track the
		// selected compiler inputs so changing a registered variant also invalidates reuse.
		FBinaryWriter Recipe;
		Recipe.WriteU32(MaterialCookedMapSchemaVersion);
		for (auto Level : SupportedMaterialFeatureLevels)
		{
			for (auto Quality : SupportedMaterialQualityLevels)
			{
				if (Context.CheckCancellation()) return;
				FMaterialCompilerEnvironment Environment;
				FMaterialShaderMapLayoutPtr Selection;
				const auto Built = BuildMaterialShaderMapId(Environment, *this, {Level, Quality}, Selection, Target->GetCookedShaderTarget());
				if (!Built)
				{
					Context.Result = {EObjectCookError::Preparation, Built.error()};
					return;
				}
				Recipe.WriteHash128(Built->Digest);
			}
		}
		Context.Dependencies.push_back({ECookBuildDependencyKind::ConfigurationValue,
			"material/shaders/" + GetObjectPath(), {}, Recipe.TakeBytes()});
#endif
	}

	auto DMaterialInterface::BeginCacheForCookedPlatformData(const ITargetPlatform* TargetPlatform) -> void
	{
		Super::BeginCacheForCookedPlatformData(TargetPlatform);
		FCookedPlatformData::Begin(*this, TargetPlatform, [this](FCookedPlatformData& Context) {
			if (IsDynamicInstance()) return;
			if (!OwnsShaderPermutation())
			{
				FResolvedMaterialProperties Properties;
				if (auto Valid = ResolveMaterialProperties(*this, Properties); !Valid)
					Context.Result = {EObjectCookError::InvalidInput, Valid.error()};
				Context.ValidatePreparedInputs = [this] { return !OwnsShaderPermutation(); };
				return;
			}
			if (GetAssetRuntimeConfiguration().RequiresCookedPayload()) {
				if (GetAssetRuntimeConfiguration().GetCookTargetPlatform() != Context.GetTargetPlatform() || !CookedProgramData.HasData())
					Context.Result = {EObjectCookError::Preparation, "No material payload for this target."};
				else
				{
					auto Read = CookedProgramData.AcquireRead();
					if (!Read) { Context.Result = {EObjectCookError::Preparation, "Cannot read material payload."}; return; }
					for (auto Level : SupportedMaterialFeatureLevels)
						for (auto Quality : SupportedMaterialQualityLevels)
						{
							std::vector<FMaterialParameterCollectionLayout> Collections;
							std::string Error;
							auto Map = DecodeMaterialCookedMap(Read->GetBytes(), Context.GetTargetPlatform(), {Level, Quality}, Collections, Error);
							if (!Map) { Context.Result = {EObjectCookError::Preparation, std::move(Error)}; return; }
							for (const auto& Shader : Map->CompiledShaders)
								Context.MaterialShaderCode.try_emplace(Shader.Stage.GetCodeHash(), Shader.Stage.GetCode());
						}
					Context.Primary = CookedProgramData;
				}
				return;
			}
#if DURIN_WITH_EDITOR
			BeginMaterialCookPreparation(Context);
#else
			Context.Result = {EObjectCookError::Preparation, "Authored material Cook preparation is unavailable in this runtime."};
#endif
		});
	}
	auto DMaterialInterface::SerializeCooked(FArchive& Ar) -> void
	{
		auto* Prepared = Ar.IsSaving() && !IsDynamicInstance()
			? FCookedPlatformData::Find(*this, Ar.GetTarget()) : nullptr;
		if (Ar.IsSaving() && !IsDynamicInstance() && !Prepared)
		{
			Ar.Fail(EArchiveFailureCode::InvalidData, "Material serialization requires current prepared Cook data.");
			return;
		}
		Super::SerializeCooked(Ar);
		if (Ar.IsError() || IsDynamicInstance()) return;
		if (!ParseTargetPlatform(Ar.GetTarget().Platform) || Ar.GetTarget().Profile != "Game")
		{
			Ar.Fail(EArchiveFailureCode::UnsupportedTarget, "Material cooked program target is unsupported.");
			return;
		}
		FBulkData* Value = &CookedProgramData;
		if (Ar.IsSaving())
		{
			Value = &Prepared->Primary;
		}
		auto Field = EnterArchiveField(Ar, {FName("Durin::DMaterialInterface"),
			FName("ProgramData"), FArchiveLogicalTypeDescriptor::BulkData()});
		Value->Serialize(Ar, {.Alignment = EditorBulkDataExternalAlignment,
			.StoragePolicy = EArchiveBulkDataStoragePolicy::AllowExternal});
	}

}
