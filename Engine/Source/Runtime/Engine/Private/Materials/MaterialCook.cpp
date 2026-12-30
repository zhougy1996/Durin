#if DURIN_WITH_EDITOR
#include "Shader/ShaderCompilerCore.h"
#include "Shader/ShaderData.h"
#include "Shader/Shader.h"
#include "ShaderFormat.h"
#include "Materials/Material.h"
#include "Texture/Texture.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/ShaderCompilingManager.h"
#include "MaterialTranslatedProgram.h"
#include "DObject/ObjectKey.h"

#include "Asset/Asset.h"
#include "Asset/Cook.h"
#include "Serialization/BinaryFormat.h"
#include "Asset/CookDependencies.h"
#include "Asset/Load.h"
#include "DObject/Package.h"
#include "MaterialCookedProgram.h"
#include "TargetPlatform.h"

namespace Durin
{
	auto DMaterialInterface::BeginMaterialCookPreparation(FCookedPlatformData& Preparation) -> void
	{
		const auto Target = Preparation.GetPlatform();
		if (!Target) { Preparation.Result = {EObjectCookError::InvalidInput, "Material Cook target or configuration is unsupported."}; return; }
		constexpr auto Count = MaterialCookedConfigurations.size();
		if (!Preparation.ReserveWorkingSet(Count * 64ull * 1024 * 1024)) return;

		struct FMaterialCookWork
		{
			std::vector<FMaterialCookRequest> Requests;
			// A canceled batch drains only tasks that lost their last consumer.
			std::vector<uint64> Draining;

			auto Cancel() -> void
			{
				auto& Manager = FShaderCompilingManager::Get();
				for (const auto& Request : Requests)
					if (const auto Id = Manager.RemoveCompilingDependency(Request.Resource)) Draining.push_back(Id);
			}
		};
		auto Work = std::make_shared<FMaterialCookWork>();
		Work->Requests.reserve(Count);
		Preparation.CancelWork = [Work] { Work->Cancel(); };
		Preparation.WaitWork = [Work] {
			for (const auto Id : Work->Draining) FShaderCompilingManager::Get().FinishCompilation(Id);
		};
		Preparation.PollWork = [Work, &Preparation, Platform = Preparation.GetTargetPlatform()] {
			auto& Manager = FShaderCompilingManager::Get();
			if (Preparation.Result && !Preparation.CheckCancellation())
			{
				bool Pending = false;
				for (const auto& Request : Work->Requests)
				{
					const auto& Resource = Request.Resource;
					const auto Id = Resource->GetGameThreadCompilingShaderMapId();
					if (Id && Manager.IsCompiling(Id)) { Pending = true; continue; }
					if (Id) Resource->FinishCompilation();
					if (!Resource->GetGameThreadShaderMap())
					{
						Preparation.Result = {EObjectCookError::Preparation,
							FormatMaterialProgramDiagnostics(Resource->GetResourceDiagnostics(), "Material Cook compilation failed.")};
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
			const auto Encoded = FMaterialCookedMapCodec::Encode(Work->Requests, Platform, Bytes);
			if (!Encoded) { Preparation.Result = {EObjectCookError::Preparation, Encoded.error()}; return true; }
			auto Bulk = FBulkData::TryCreateDetached(Bytes);
			if (!Bulk) { Preparation.Result = {EObjectCookError::Preparation, FormatBulkDataError(Bulk.error())}; return true; }
			Preparation.Primary = std::move(*Bulk);
			for (const auto& Request : Work->Requests)
				for (const auto& Shader : Request.Resource->GetGameThreadShaderMap()->CompiledShaders)
					Preparation.MaterialShaderCode.try_emplace(Shader.GetCodeHash(), Shader.GetCode());
			return true;
		};

		const auto ShaderTarget = Target->GetCookedShaderTarget();
		const auto Backend = IsMetalShaderTarget(ShaderTarget) ? ERHIBackend::Metal : ERHIBackend::Vulkan;
		for (const auto& [Level, Quality] : MaterialCookedConfigurations)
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
			auto Snapshot = CaptureMaterialGraph(*this, Environment, *Selection);
			if (!Snapshot)
			{
				Preparation.Result = {EObjectCookError::Preparation, FormatMaterialProgramDiagnostics(Snapshot.error(), "Material Cook snapshot failed.")};
				Work->Cancel();
				return;
			}
			auto& Request = Work->Requests.emplace_back();
			Request.Collections = Snapshot->Collections;
			auto& Resource = Request.Resource;
			Resource = std::make_shared<FMaterialResource>(Configuration);
			auto Capture = std::make_shared<const FMaterialGraphCapture>(std::move(*Snapshot));
			Resource->BeginCompileShaderMap(std::move(Capture), std::move(Environment), nullptr, std::move(Selection), *Built);
			if (Resource->GetResourceStatus().State == EMaterialResourceState::Failed)
			{
				Preparation.Result = {EObjectCookError::Preparation,
					FormatMaterialProgramDiagnostics(Resource->GetResourceDiagnostics(), "Material Cook submission failed.")};
				Work->Cancel();
				return;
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

	auto DMaterialInterface::OnCookEvent(ECookEvent Event, FObjectCookContext& Context) const -> void
	{
		Super::OnCookEvent(Event, Context);
		if (Event != ECookEvent::PlatformCookDependencies || !Context.bCooking || !Context.Result
			|| ResolveShaderResourceOwner() != this || GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		const auto Platform = ParseTargetPlatform(Context.Target.Platform);
		const auto* Target = Platform ? ResolveTargetPlatform(*Platform) : nullptr;
		if (!Target)
		{
			Context.Result = {EObjectCookError::InvalidInput, "Unsupported material Cook target."};
			return;
		}
		// SerializeCooked flattens function defaults onto the base. Their texture
		// packages must survive even when all authored routes go through stripped graphs.
		if (const auto* Base = Cast<DMaterial>(this))
			for (const auto& Definition : Base->GetParameterDefinitions())
				if (Definition.Type == EMaterialParameterType::Texture)
					if (const auto* Texture = Definition.Value.GetTexture().Texture.Get())
						Context.RuntimeReferences.push_back(Texture);
		// Package dependencies cover the authored graph and parent overrides. Track the
		// selected compiler inputs so changing a registered variant also invalidates reuse.
		FBinaryWriter Recipe;
		Recipe.WriteU32(MaterialCookedMapSchemaVersion);
		for (const auto& [Level, Quality] : MaterialCookedConfigurations)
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
		Context.Dependencies.push_back({ECookBuildDependencyKind::ConfigurationValue,
			"material/shaders/" + GetObjectPath(), {}, Recipe.TakeBytes()});
	}

	auto FMaterialCookedMapCodec::CopyShaderCode(FCookedPlatformData& Context) const -> std::expected<void, std::string>
	{
		const auto Library = GetCookedShaderLibrary();
		if (!Library) return std::unexpected(Library.error());
		for (const auto& [Level, Quality] : MaterialCookedConfigurations)
		{
			if (Context.CheckCancellation()) return std::unexpected("Material transfer canceled.");
			const auto Decoded = Decode(Level, Quality);
			if (!Decoded) return std::unexpected(Decoded.error());
			// Finalization moved the stage metadata into the shared map resource.
			const auto* Resource = Decoded->Map->ShaderContent->GetResource();
			for (uint32 Index = 0; Index < Resource->GetNumShaders(); ++Index)
			{
				const auto& Stage = Resource->GetStage(Index);
				const auto Hash = Stage.GetCodeHash();
				std::string Error;
				const auto Found = Context.MaterialShaderCode.find(Hash);
				auto Code = Found == Context.MaterialShaderCode.end() ? Library->LoadShaderCode(Hash, &Error) : Found->second;
				if (Code.IsEmpty()) return std::unexpected(std::move(Error));
				if (!ShaderFormat::ResolveSharedShaderCode(Stage, Code))
					return std::unexpected("Cooked material stage identity mismatch.");
				Context.MaterialShaderCode.try_emplace(Hash, std::move(Code));
			}
		}
		return {};
	}

	auto DMaterialInterface::BeginCacheForCookedPlatformData(const ITargetPlatform* TargetPlatform) -> void
	{
		Super::BeginCacheForCookedPlatformData(TargetPlatform);
		FCookedPlatformData::Begin(*this, TargetPlatform, [this](FCookedPlatformData& Context) {
			if (IsDynamicInstance()) return;
			if (ResolveShaderResourceOwner() != this)
			{
				FResolvedMaterialProperties Properties;
				if (auto Valid = ResolveMaterialProperties(*this, Properties); !Valid)
					Context.Result = {EObjectCookError::InvalidInput, Valid.error()};
				Context.ValidatePreparedInputs = [this] {
					const auto* Owner = ResolveShaderResourceOwner();
					return Owner && Owner != this;
				};
				return;
			}
			if (!GetAssetRuntimeConfiguration().RequiresCookedPayload())
			{
				BeginMaterialCookPreparation(Context);
				return;
			}
			if (GetAssetRuntimeConfiguration().GetCookTargetPlatform() != Context.GetTargetPlatform() || !CookedProgramData.HasData())
			{
				Context.Result = {EObjectCookError::Preparation, "No material payload for this target."};
				return;
			}
			auto Read = CookedProgramData.AcquireRead();
			if (!Read) { Context.Result = {EObjectCookError::Preparation, Read.error().Message}; return; }
			const auto Program = FMaterialCookedMapCodec::Open(Read->GetBytes(), Context.GetTargetPlatform());
			if (!Program) { Context.Result = {EObjectCookError::Preparation, Program.error()}; return; }
			if (auto Result = Program->CopyShaderCode(Context); !Result)
			{
				if (Context.Result) Context.Result = {EObjectCookError::Preparation, std::move(Result.error())};
				return;
			}
			Context.Primary = CookedProgramData;
		});
	}
}
#endif
