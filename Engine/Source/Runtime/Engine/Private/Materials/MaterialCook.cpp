#if DURIN_WITH_EDITOR
#include "Shader/ShaderCompilerCore.h"
#include "Shader/Shader.h"
#include "Shader/ShaderCookedLibrary.h"
#include "Misc/TargetIdentity.h"
#include "Materials/Material.h"
#include "Materials/MaterialInstance.h"
#include "Materials/MaterialParameters.h"
#include "Materials/MaterialShared.h"
#include "Texture/Texture.h"
#include "Materials/MaterialShaderMap.h"
#include "Shader/ShaderCompilingManager.h"
#include "MaterialShaderMapInputs.h"
#include "DObject/ObjectKey.h"

#include "Asset/Asset.h"
#include "Asset/Cook.h"
#include "Serialization/MemoryArchive.h"
#include "Asset/CookDependencies.h"
#include "Asset/Load.h"
#include "DObject/Package.h"
#include "MaterialCookedProgram.h"
#include "TargetPlatform.h"

namespace Durin
{
	using FMaterialCookReferences = std::array<FShaderMapResourceCode, MaterialSupportedConfigurationCount>;

	static auto BindCookReferences(FCookedPlatformData& Prepared, FMaterialCookReferences Codes) -> void
	{
		Prepared.RegisterCookedReferences = [Codes = std::move(Codes)](std::string_view Package) {
			return FShaderLibraryCooker::AddShaderCode(Package, Codes);
		};
	}

	auto DMaterialInterface::BeginMaterialCookPreparation(FCookedPlatformData& Preparation, const FMaterialShaderMapSource& Source) -> void
	{
		const auto Target = Preparation.GetPlatform();
		if (!Target) { Preparation.Result = {EObjectCookError::InvalidInput, "Material Cook target or configuration is unsupported."}; return; }
		constexpr auto Count = MaterialCookedConfigurations.size();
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
		Preparation.PollWork = [Work, OwnerKey = FObjectKey(this), &Preparation] {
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
				return true;
			}
			FByteBuffer Bytes;
			const auto* Owner = Cast<DMaterialInterface>(OwnerKey.ResolveObjectPtr());
			if (!IsValid(Owner))
			{
				Preparation.Result = {EObjectCookError::Preparation, "Material Cook owner is unavailable."};
				return true;
			}
			FMaterialCookReferences Codes;
			const auto Encoded = FMaterialCookedMapCodec::Encode(*Owner, Work->Resources, Preparation.GetTargetPlatform(), Codes, Bytes);
			if (!Encoded) { Preparation.Result = {EObjectCookError::Preparation, Encoded.error()}; return true; }
			auto Bulk = FBulkData::TryCreateDetached(Bytes);
			if (!Bulk) { Preparation.Result = {EObjectCookError::Preparation, FormatBulkDataError(Bulk.error())}; return true; }
			Preparation.Primary = std::move(*Bulk);
			BindCookReferences(Preparation, std::move(Codes));
			return true;
		};

		const auto ShaderTarget = Target->GetCookedShaderTarget();
		const auto Backend = IsMetalShaderTarget(ShaderTarget) ? ERHIBackend::Metal : ERHIBackend::Vulkan;
		for (const auto& [Level, Quality] : MaterialCookedConfigurations)
		{
			if (Preparation.CheckCancellation()) return;
			const FMaterialCompilationConfiguration Configuration{Level, Quality, Backend};
			auto Built = Source.BuildInputs(Configuration, ShaderTarget);
			if (!Built)
			{
				Preparation.Result = {EObjectCookError::Preparation, Built.error()};
				Work->Cancel();
				return;
			}
			auto& Resource = Work->Resources.emplace_back(std::make_shared<FMaterialResource>(Configuration));
			if (!Resource->BeginCompileShaderMap(*this, *Source.Chain.Root, std::move(*Built)))
			{
				Preparation.Result = {EObjectCookError::Preparation,
					FormatMaterialProgramDiagnostics(Resource->GetResourceDiagnostics(), "Material Cook submission failed.")};
				Work->Cancel();
				return;
			}
		}

		struct FOwnerStamp { FObjectKey Owner; uint64 Authored; };
		std::vector<FOwnerStamp> Owners;
		for (const auto* Instance : Source.Chain.Instances())
			Owners.push_back({FObjectKey(Instance), Instance->GetMaterialContentRevision()});
		const auto* Base = Source.Chain.Root;
		Owners.push_back({FObjectKey(Base), Base->GetMaterialContentRevision()});
		Preparation.ValidatePreparedInputs = [Summary = Source.Summary, Owners = std::move(Owners), ShaderRevision = GetShaderReloadGeneration()] {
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
			|| GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		const FMaterialShaderMapSource Source(*this);
		if (!Source.bOwnsShaders) return;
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
				if (Definition.GetType() == EMaterialParameterType::Texture)
					if (const auto* Texture = Definition.Value.GetTexture().Texture.Get())
						Context.RuntimeReferences.push_back(Texture);
		// Package dependencies cover the authored graph and parent overrides. Track the
		// selected compiler inputs so changing a registered variant also invalidates reuse.
		FByteBuffer RecipeStorage;
		FMemoryWriter Recipe(RecipeStorage);
		Recipe.WriteInteger<uint32>(MaterialCookedMapSchemaVersion);
		// The base declaration stream changes independently of the cooked shader map codec.
		if (Cast<DMaterial>(this)) Recipe.WriteString("Durin.CookedMaterialParameters.v2");
		for (const auto& [Level, Quality] : MaterialCookedConfigurations)
		{
			if (Context.CheckCancellation()) return;
			const auto Built = Source.BuildInputs({Level, Quality}, Target->GetCookedShaderTarget());
			if (!Built)
			{
				Context.Result = {EObjectCookError::Preparation, Built.error()};
				return;
			}
			Recipe.WriteHash128(Built->Id.Digest);
		}
		Context.Dependencies.push_back({ECookBuildDependencyKind::ConfigurationValue,
			"material/shaders/" + GetObjectPath(), {}, std::move(RecipeStorage)});
	}

	auto FMaterialCookedMapCodec::ReadShaderReferences(std::span<FShaderMapResourceCode> Codes) const
		-> std::expected<void, std::string>
	{
		if (Codes.size() != Sections.size()) return std::unexpected("Incomplete material configuration set");
		for (size_t Index = 0; Index < Sections.size(); ++Index)
			if (auto Result = Codes[Index].ReadReference(Sections[Index].ShaderMap); !Result) return Result;
		return {};
	}

	auto DMaterialInterface::BeginCacheForCookedPlatformData(const ITargetPlatform* TargetPlatform) -> void
	{
		Super::BeginCacheForCookedPlatformData(TargetPlatform);
		FCookedPlatformData::Begin(*this, TargetPlatform, [this](FCookedPlatformData& Context) {
			if (IsDynamicInstance()) return;
			const FMaterialShaderMapSource Source(*this);
			if (!Source.Properties)
			{
				Context.Result = {EObjectCookError::InvalidInput, Source.Properties.error()};
				return;
			}
			if (!Source.bOwnsShaders)
			{
				Context.ValidatePreparedInputs = [this] {
					const auto* Owner = ResolveShaderResourceOwner();
					return Owner && Owner != this;
				};
				return;
			}
			if (!GetAssetRuntimeConfiguration().RequiresCookedPayload())
			{
				BeginMaterialCookPreparation(Context, Source);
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
			FMaterialCookReferences Codes;
			if (auto Result = Program->ReadShaderReferences(Codes); !Result)
			{
				Context.Result = {EObjectCookError::Preparation, std::move(Result.error())};
				return;
			}
			Context.Primary = CookedProgramData;
			BindCookReferences(Context, std::move(Codes));
		});
	}
}
#endif
