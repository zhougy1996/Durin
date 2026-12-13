#include "Shader/ShaderCompilerCore.h"
#include "Tasks/CancellationToken.h"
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
	namespace
	{
#if DURIN_WITH_EDITOR
		// Shared authored preparation; callers own admission, waiting and publication.
		auto BeginMaterialCookPreparation(DMaterialInterface& Material, FCookedPlatformData& Preparation) -> void
		{
			std::vector<FMaterialCompilationConfiguration> Configurations;
			for (auto Level : SupportedMaterialFeatureLevels)
				for (auto Quality : SupportedMaterialQualityLevels) Configurations.push_back({Level, Quality});
			const auto Target = Preparation.GetPlatform();
			if (!Target) { Preparation.Result = {EObjectCookError::InvalidInput, "Material Cook target or configuration is unsupported."}; return; }
			// Reserve space for overlapping snapshots, compiler results and the encoded maps.
			if (!Preparation.ReserveWorkingSet(Configurations.size() * 64ull * 1024 * 1024)) return;
			struct FMaterialCookWork
			{
				std::vector<MaterialBuildPrivate::FMaterialProgramCompileHandle> Compiles;
				std::vector<FMaterialCompilerResult> Results;
				std::mutex Mutex;
				std::atomic<bool> Failed = false;
				std::string Failure;
				Tasks::FCancellationToken Cancellation;
				auto Cancel() -> void {
					Cancellation.Cancel();
					for (const auto& Compile : Compiles) FShaderCompilingManager::Get().CancelCompilation(Compile);
				}
			};
			auto Work = std::make_shared<FMaterialCookWork>();
			struct FCookInput { std::shared_ptr<const MIR::FCompilerInput> Graph; FMaterialShaderSelection Selection; };
			std::vector<FCookInput> Inputs;
			Work->Results.resize(Configurations.size());
			for (const auto& Configuration : Configurations) {
				if (Preparation.CheckCancellation()) return;
				FMaterialCompilerEnvironment Environment;
				FMaterialShaderSelection Selection;
				if (auto Built = BuildMaterialCompilerEnvironment(Environment, Material, Configuration, Selection, Target->GetCookedShaderTarget()); !Built) {
					Preparation.Result = {EObjectCookError::Preparation, Built.error()}; return;
				}
				auto Snapshot = SnapshotMaterialCompilerInput(Material, std::move(Environment), Selection);
				if (!Snapshot) { Preparation.Result = {EObjectCookError::Preparation, FormatMaterialProgramDiagnostics(Snapshot.Diagnostics, "Material Cook snapshot failed.")}; return; }
				Inputs.push_back({std::make_shared<const MIR::FCompilerInput>(std::move(Snapshot.Snapshot->Input)), std::move(Selection)});
			}
			struct FOwnerStamp { FObjectKey Owner; uint64 Authored; };
			std::vector<FOwnerStamp> Owners;
			for (const DMaterialInterface* Owner = &Material; Owner; Owner = Owner->GetParent()) {
				const auto Revision = Owner->GetMaterialContentRevision();
				Owners.push_back({FObjectKey(Owner), Revision});
			}
			const auto* Base = Cast<DMaterial>(ResolveObjectKey(Owners.back().Owner));
			check(Base);
			Preparation.ValidatePreparedInputs = [Summary = Base->GetCachedExpressionData(), Owners = std::move(Owners), ShaderRevision = GetShaderReloadGeneration()] {
				if (ShaderRevision != GetShaderReloadGeneration()) return false;
				const auto* Root = Cast<DMaterial>(ResolveObjectKey(Owners.back().Owner));
				if (!IsValid(Root) || Summary != Root->GetCachedExpressionData()) return false;
				for (const auto& Stamp : Owners) {
					const auto* Owner = Cast<DMaterialInterface>(ResolveObjectKey(Stamp.Owner));
					if (!Owner) return false;
					const auto Revision = Owner->GetMaterialContentRevision();
					if (Stamp.Authored != Revision) return false;
				}
				return true;
			};
			Preparation.CancelWork = [Work] { Work->Cancel(); };
			Preparation.WaitWork = [Work] { for (const auto& Compile : Work->Compiles) FShaderCompilingManager::Get().FinishCompilation(Compile); };
			Preparation.PollWork = [Work, &Preparation, Platform = Preparation.GetTargetPlatform()] {
				if (Preparation.CheckCancellation() || Work->Failed.load()) Work->Cancel();
				for (const auto& Compile : Work->Compiles)
					if (FShaderCompilingManager::Get().IsCompiling(Compile)) return false;
				if (Preparation.CheckCancellation()) return true;
				if (Work->Failed.load()) { Preparation.Result = {EObjectCookError::Preparation, Work->Failure}; return true; }
				FByteBuffer Bytes;
				const auto Encoded = EncodeMaterialCookedMaps(Work->Results, Platform, Bytes);
				if (!Encoded) { Preparation.Result = {EObjectCookError::Preparation, Encoded.error()}; return true; }
				auto Bulk = FBulkData::TryCreateDetached(Bytes);
				if (!Bulk) { Preparation.Result = {EObjectCookError::Preparation, FormatBulkDataError(Bulk.error())}; return true; }
				Preparation.Primary = std::move(*Bulk);
				for (const auto& Result : Work->Results)
					for (const auto& Shader : Result.GetShaderMap().CompiledShaders)
						Preparation.MaterialShaderCode.try_emplace(Shader.CodeHash, Shader.Code);
				return true;
			};
			for (size_t Index = 0; Index < Inputs.size(); ++Index) {
				auto Submitted = FShaderCompilingManager::Get().CompileMaterial(Inputs[Index].Graph,
					{.IsCancellationRequested = [Weak = std::weak_ptr(Work)] { auto Owner = Weak.lock(); return !Owner || Owner->Cancellation.IsCanceled(); }, .Selection = Inputs[Index].Selection},
					[Work, Index](FMaterialCompilerResult Result) {
						std::lock_guard Lock(Work->Mutex);
						if (!Result && Result.Status != EMaterialProgramStatus::Canceled && !Work->Failed.load()) {
							Work->Failure = FormatMaterialProgramDiagnostics(Result.Diagnostics, "Material Cook compilation failed.");
							Work->Failed.store(true);
						}
						Work->Results[Index] = std::move(Result);
					});
				if (!Submitted) {
					{ std::lock_guard Lock(Work->Mutex); Work->Failure = Submitted.error(); Work->Failed.store(true); }
					Work->Cancel(); break;
				}
				Work->Compiles.push_back(std::move(*Submitted));
			}
		}
#endif
	}

	auto DMaterialInterface::OnCookEvent(ECookEvent Event, FObjectCookContext& Context) const -> void
	{
		Super::OnCookEvent(Event, Context);
		if (Event != ECookEvent::PlatformCookDependencies || !Context.bCooking || !Context.Result
			|| !OwnsCookedShaderResource() || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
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
				FMaterialShaderSelection Selection;
				if (auto Built = BuildMaterialCompilerEnvironment(Environment, *this, {Level, Quality}, Selection,
					Target->GetCookedShaderTarget()); !Built)
				{
					Context.Result = {EObjectCookError::Preparation, Built.error()};
					return;
				}
				Recipe.WriteHash128(BuildAuthoredShaderMapId(Environment, GetStaticProperties(), *Selection).Digest);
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
			if (!OwnsCookedShaderResource())
			{
				FResolvedMaterialProperties Properties;
				if (auto Valid = ResolveMaterialProperties(*this, Properties); !Valid)
					Context.Result = {EObjectCookError::InvalidInput, Valid.error()};
				Context.ValidatePreparedInputs = [this] { return !OwnsCookedShaderResource(); };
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
								Context.MaterialShaderCode.try_emplace(Shader.CodeHash, Shader.Code);
						}
					Context.Primary = CookedProgramData;
				}
				return;
			}
#if DURIN_WITH_EDITOR
			BeginMaterialCookPreparation(*this, Context);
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
