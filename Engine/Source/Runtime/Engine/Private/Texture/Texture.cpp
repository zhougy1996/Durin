#include "Texture/Texture.h"
#include "Texture/VolumeTexture.h"
#include "Materials/MaterialInterface.h"
#include "Materials/MaterialRenderProxy.h"
#include "Materials/ObjectCacheContext.h"
#include "DObject/Class.h"
#include "Asset/Cook.h"
#include "RHITextureReference.h"
#include "Tasks/TaskScheduler.h"
#include "DObject/PropertyChange.h"

#include "DObject/Package.h"

#include "Asset/AssetCompilingManager.h"
#include "Asset/Load.h"
#include "Asset/Asset.h"
#include "Asset/AssetCook.h"
#include "Logging/LogMacros.h"
#include "Asset/BulkData.h"

#include "DynamicRHI.h"
#include "RenderingThread.h"
#include "RHICommandList.h"
#include "RenderResource.h"
#include "Texture/TexturePlatformCache.h"
#if DURIN_WITH_EDITORONLY_DATA
#include "TextureCompilingManager.h"
#endif
#include "Threading/RunnableThread.h"

namespace Durin
{
	namespace
	{
		auto FinishTextureBuildBeforeEdit(DTexture& Texture) -> void
		{
#if DURIN_WITH_EDITORONLY_DATA
			if (AssetPrivate::HasPendingTextureSettingsBuild(Texture))
				FAssetCompilingManager::Get().MarkCompilationAsCanceled(Texture);
#endif
			Texture.BlockOnAnyAsyncBuild();
		}
	}

	auto DTexture::BeginCacheForCookedPlatformData(const ITargetPlatform* TargetPlatform) -> void
	{
		Super::BeginCacheForCookedPlatformData(TargetPlatform);
		FCookedPlatformData::Begin(*this, TargetPlatform, [this](FCookedPlatformData& Context) {
			if (Context.CheckCancellation()) return;
			if (GetAssetRuntimeConfiguration().RequiresCookedPayload())
			{
				if (GetAssetRuntimeConfiguration().GetCookTargetPlatform() == Context.GetTargetPlatform() && CookedPlatformData.HasData())
					Context.Primary = CookedPlatformData;
				else Context.Result = {EObjectCookError::InvalidInput, "Cooked texture is missing or targets another platform."};
				return;
			}
#if DURIN_WITH_EDITORONLY_DATA
			Context.ValidatePreparedInputs = [this, Revision = AuthoredBuildRevision] {
				return Revision == AuthoredBuildRevision;
			};
			PrepareCookedPlatformData(Context);
#else
			Context.Result = {EObjectCookError::InvalidInput, "Authored texture Cook requires editor data."};
#endif
		});
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DTexture::GetAssetRegistryTags(FAssetRegistryTagsContext Context) const -> void
	{
		Super::GetAssetRegistryTags(Context);
		if (const auto* Import = GetAssetImportData())
			Import->GetSourceData().AddSourceFileTag(Context);
		if (!Source.GetWidth() || !Source.GetHeight() || Source.GetLayers().empty()) return;
		std::string Dimensions = std::format("{}x{}", Source.GetWidth(), Source.GetHeight());
		const uint32 Depth = std::max(Source.GetDepth(), Source.GetNumSlices());
		if (Depth > 1) Dimensions += std::format("x{}", Depth);
		Context.AddTag("Dimensions", std::move(Dimensions));
		Context.AddTag("SourceMips", std::to_string(Source.GetLayers().front().NumMips));
		if (const auto* Formats = FindEnumByQualifiedName("Durin::ETextureSourceFormat"))
			if (const auto* Format = Formats->FindValueRecordByValue(static_cast<uint64>(Source.GetFormat())))
				Context.AddTag("SourceFormat", Format->Name.ToString());
	}
#endif

	DTexture::DTexture(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer)
	{
		InitTextureReference();
#if DURIN_WITH_EDITORONLY_DATA
		Source.BindOwner(this);
#endif
	}

	DTexture::~DTexture()
	{
		check(HasAnyInternalFlags(EObjectInternalFlags::BeginDestroyed));
		check(!TextureReference.IsInitialized());
		check(RenderThreadResource == nullptr);
		check(RenderResource == nullptr);
	}

	auto DTexture::ValidateLoadedObjectGraph(const FObjectGraphLoadContext& Context) const -> std::expected<void, FObjectValidationError>
	{
		if (auto Result = Super::ValidateLoadedObjectGraph(Context); !Result) return Result;
		if (Context.bCooked)
			return CookedPlatformData.GetMetadata().LogicalSize != 0 ? std::expected<void, FObjectValidationError>{}
				: RejectLoadedObjectGraph(GetObjectPath(), "Required cooked PlatformData field is missing.");
#if DURIN_WITH_EDITORONLY_DATA
		return Source.IsValid() ? std::expected<void, FObjectValidationError>{}
			: RejectLoadedObjectGraph(GetObjectPath(), "Invalid or unsupported texture source.");
#else
		return RejectLoadedObjectGraph(GetObjectPath(),
			"Authored texture packages require editor-only data support.");
#endif
	}

	auto DTexture::PostLoad() -> void
	{
		if (IsPendingKill()) return;
#if DURIN_WITH_EDITORONLY_DATA
		Source.BindOwner(this);
#endif
		if (GetAssetRuntimeConfiguration().RequiresCookedPayload())
		{
			if (CookedPlatformData.GetMetadata().LogicalSize == 0)
			{
				DURIN_ERROR("PostLoad '{}': required cooked PlatformData field is missing.", GetObjectPath());
				return;
			}
			ResetPlatformData();
			BeginCachePlatformData();
			return;
		}
#if DURIN_WITH_EDITORONLY_DATA
		if (!Source.IsValid())
		{
			DURIN_ERROR("PostLoad '{}': invalid or unsupported texture source.", GetObjectPath());
			return;
		}
		BeginCachePlatformData();
#else
		DURIN_ERROR("PostLoad '{}': authored texture packages require editor-only data support.", GetObjectPath());
#endif
	}

	auto DTexture::Modify(bool bAlwaysMarkDirty) -> bool
	{
		FinishTextureBuildBeforeEdit(*this);
		return !IsPendingKill() && Super::Modify(bAlwaysMarkDirty);
	}

	auto DTexture::PreEditChangeProperty(FPropertyEditProposal& Proposal) -> std::expected<void, FObjectValidationError>
	{
		FinishTextureBuildBeforeEdit(*this);
		if (IsPendingKill()) return std::unexpected(FObjectValidationError{.Code = EObjectValidationError::ModuleRejected,
			.ObjectPath = GetObjectPath(), .Message = "Texture owner is being destroyed."});
		return Super::PreEditChangeProperty(Proposal);
	}

	auto DTexture::PreEditUndo() -> void
	{
		FinishTextureBuildBeforeEdit(*this);
		Super::PreEditUndo();
	}

	auto DTexture::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		Super::PostEditChangeProperty(Event);
#if DURIN_WITH_EDITORONLY_DATA
		if (Event.MemberProperty && Event.Origin == EPropertyChangeOrigin::Edit)
		{
			const FName Name = Event.MemberProperty->NamePrivate;
			if ((Name == FName("Filter") || Name == FName("AddressX") || Name == FName("AddressY"))
				&& !(Event.ChangeType & EPropertyChangeType::Interactive) && !IsTemplateObject()
				&& HasPlatformData() && GDynamicRHI && IsRenderingThreadRunning())
				UpdateResource();
		}
		// Named-property edits have their own validation/application path. Its
		// completion must not reopen compilation after applying the product.
		if (Event.MemberProperty || (Event.ChangeType & EPropertyChangeType::Interactive) || IsTemplateObject()
			|| GetAssetRuntimeConfiguration().RequiresCookedPayload()) return;
		BlockOnAnyAsyncBuild();
		if (IsPendingKill()) return;
		// Keep the published allocation visible until the asynchronous replacement is ready.
		InvalidateAuthoredBuild(true);
		ResetPlatformData();
		BeginCachePlatformData();
#endif
	}

	auto DTexture::BeginCachePlatformData() -> void
	{
		CachePlatformData(true);
	}

	auto DTexture::CachePlatformData(bool bAsyncCache) -> void
	{
		CheckGameThread();
		if (IsPendingKill()) return;
		if (!IsAsyncCacheComplete())
		{
			if (!bAsyncCache) (void)FinishCachePlatformData();
			return;
		}
		if (HasPlatformData()) return;
		if (GetAssetRuntimeConfiguration().RequiresCookedPayload())
		{
			if (!bAsyncCache || IsTaskSchedulerRunning())
			{
				LoadCookedPlatformData(bAsyncCache);
			}
			return;
		}
		BuildPlatformDataForLoad(bAsyncCache);
	}

	auto DTexture::IsAsyncCacheComplete() const -> bool
	{
		CheckGameThread();
		if (CookedLoad) return false;
		return !HasPendingTextureCompilation(*this);
	}

	auto DTexture::FinishCachePlatformData(double TimeoutSeconds) -> bool
	{
		CheckGameThread();
		if (!std::isfinite(TimeoutSeconds) || TimeoutSeconds < 0.0) return false;
		if (IsPendingKill()) return false;
		// A query must not consume an already-computed authored result either.
		if (TimeoutSeconds == 0.0) return HasPlatformData();
		if (!GetAssetRuntimeConfiguration().RequiresCookedPayload())
			return FinishTextureCompilation(*this, TimeoutSeconds);
		if (HasPlatformData()) return true;
		if (const auto Request = CookedLoad)
		{
			if (!Request->Wait(TimeoutSeconds)) return false;
			// The family's setter retires the request and publication action.
			const auto Publish = CookedPublication;
			if (Publish) Publish();
		}
		return !IsPendingKill() && HasPlatformData();
	}

	auto DTexture::BlockOnAnyAsyncBuild() -> void
	{
		CheckGameThread();
		while (HasPendingTextureCompilation(*this))
			FAssetCompilingManager::Get().FinishCompilationForObject(*this);
	}

	auto DTexture::BeginDestroy() -> void
	{
		SetInternalFlags(EObjectInternalFlags::BeginDestroyed);
		if (CookedLoad) { CookedLoad->Cancel(); CookedLoad.reset(); }
		CookedPublication = {};
		FAssetCompilingManager::Get().MarkCompilationAsCanceled(*this);
		if (IsRenderingThreadRunning())
		{
			EnqueueRenderCommandDeferred("ReleaseMaterialTexture", [this](FRHICommandListImmediate&) {
				FMaterialRenderProxy::ReleaseTexture_RenderThread(this);
			});
			if (!bTextureReferenceInitialized) ResourceFence.BeginFence();
		}
		BeginFinalReleaseResource();
		Super::BeginDestroy();
	}

	void DTexture::BeginFinalReleaseResource()
	{
		if (!bTextureReferenceInitialized) return;
		ReleaseResource();
		TextureReference.BeginRelease_GameThread();
		bTextureReferenceInitialized = false;
		ResourceFence.BeginFence();
	}

	auto DTexture::IsReadyForFinishDestroy() -> bool
	{
		return Super::IsReadyForFinishDestroy() && ResourceFence.IsFenceComplete();
	}

	auto DTexture::FinishDestroy() -> void
	{
		check(!RenderResource && !RenderThreadResource && !TextureReference.IsInitialized());
		Super::FinishDestroy();
	}

	void DTexture::InitTextureReference()
	{
		if (!bTextureReferenceInitialized && GDynamicRHI && IsRenderingThreadRunning() && IsInGameThread()
			&& !IsClassDefaultObject())
		{
			TextureReference.BeginInit_GameThread();
			TextureReferenceFence.BeginFence();
			bTextureReferenceInitialized = true;
		}
	}

	void DTexture::InitPendingResource()
	{
		// Keep a resident allocation visible during a rebuild.
		if (!RenderResource && GDynamicRHI && IsRenderingThreadRunning()) UpdateResource();
	}

	auto DTexture::GetTextureReferenceRHI() const -> FRHITextureReferenceRef
	{
		if (!IsInRenderingThread())
		{
			CheckGameThread();
			if (!bTextureReferenceInitialized || IsPendingKill()) return {};
			if (!TextureReferenceFence.IsFenceComplete()) TextureReferenceFence.Wait();
		}
		return TextureReference.GetTextureReferenceRHI();
	}

	auto DTexture::GetResource() -> FTextureResource*
	{
		return const_cast<FTextureResource*>(std::as_const(*this).GetResource());
	}

	auto DTexture::GetResource() const -> const FTextureResource*
	{
		if (IsInRenderingThread()) return RenderThreadResource;
		CheckGameThread();
		return RenderResource.get();
	}

	auto DTexture::HasPendingRenderResourceInitialization() const -> bool
	{
		CheckGameThread();
		return RenderResource && !ResourceFence.IsFenceComplete();
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DTexture::ReplaceSourceStorage(FTextureSource Value) -> bool
	{
		CheckGameThread();
		if (!Value.IsValid() || Value.GetIdentity() != Source.GetIdentity()
			|| Value.GetBulkData().GetInstanceId() != Source.GetBulkData().GetInstanceId()) return false;
		const auto Before = Source.GetMipData();
		const auto After = Value.GetMipData();
		if (!Before.IsValid() || !After.IsValid()
			|| !std::ranges::equal(Before.GetData().GetBytes(), After.GetData().GetBytes())) return false;
		Source = std::move(Value);
		Source.BindOwner(this);
		return true;
	}

	auto DTexture::SetSource(FTextureSource Value) -> void
	{
		CheckGameThread();
		BlockOnAnyAsyncBuild();
		if (IsPendingKill()) return;
		AdoptBuildSource(std::move(Value));
		InvalidateAuthoredBuild();
	}

	auto DTexture::AdoptBuildSource(FTextureSource Value) -> void
	{
		CheckGameThread();
		Source = std::move(Value);
		Source.BindOwner(this);
	}

	auto DTexture::InvalidateAuthoredBuild(bool bKeepPreview) -> void
	{
		CheckGameThread();
		++AuthoredBuildRevision;
		CookedPlatformData = {};
		if (!bKeepPreview)
		{
			ResetPlatformData();
			InvalidateRenderResource();
		}
	}
#endif

	auto DTexture::InvalidateRenderResource() -> void
	{
		CheckGameThread();
		if (CookedLoad) { CookedLoad->Cancel(); CookedLoad.reset(); }
		CookedPublication = {};
		ReleaseResource();
	}

	auto DTexture::ReleaseResource() -> void
	{
		if (!RenderResource) return;
		CheckGameThread();
		EnqueueRenderCommandDeferred("ReleaseTextureResource",
			[this, Resource = std::move(RenderResource)](FRHICommandListImmediate&) {
				check(RenderThreadResource == Resource.get());
				RenderThreadResource = nullptr;
				Resource->ReleaseResource();
			});
	}

#if DURIN_WITH_EDITORONLY_DATA
	auto DTexture::SetAssetImportData(DAssetImportData& Value) -> void
	{
		CheckGameThread();
		check(Value.GetOuter() == this);
		AssetImportData = &Value;
	}
#endif

	void DTexture::RefreshMaterialSamplers(std::span<const FWeakObjectPtr> Textures)
	{
		if (Textures.empty() || !IsRenderingThreadRunning()) return;
		FObjectCacheContext Context;
		std::unordered_set<DMaterialInterface*> Materials;
		for (const auto& Weak : Textures)
		{
			auto* Texture = Cast<DTexture>(Weak.Get());
			if (!IsValid(Texture) || !Texture->GetResource() || Cast<DVolumeTexture>(Texture)) continue;
			for (auto* Material : Context.GetMaterialsAffectedByTexture(Texture))
				Materials.insert(Material);
		}
		Context.EndDiscovery();
		for (auto* Material : Materials)
			if (IsValid(Material)) Material->RecacheUniformExpressions();
	}

	auto DTexture::UpdateResource() -> void
	{
		UpdateResourceInternal();
		if (RenderResource) RefreshMaterialSamplers(std::array{FWeakObjectPtr(this)});
	}

	void DTexture::UpdateResourceInternal()
	{
		CheckGameThread();
		if (IsPendingKill())
		{
			DURIN_WARN(
				"Texture render-resource build rejected after object teardown began. (texture: {})",
				GetObjectPath());
			return;
		}
		ReleaseResource();
		if (!HasPlatformData() && IsAsyncCacheComplete())
		{
			DURIN_WARN(
				"Texture render-resource build rejected without valid platform data. (texture: {})",
				GetObjectPath());
			return;
		}
		if (!GDynamicRHI || !IsRenderingThreadRunning())
		{
			DURIN_WARN("Texture upload requires an RHI and open render-command admission. (texture: {})", GetObjectPath());
			return;
		}
		InitTextureReference();
		if (!bTextureReferenceInitialized) return;
		RenderResource = CreateResource(&TextureReference);
		if (!RenderResource) return;
#if DURIN_BUILD_DEBUG
		RenderResource->SetDebugOwner(GetPackage()
			? FName(GetPackage()->GetPackagePath()) : FName("<transient DTexture>"));
#endif
		EnqueueRenderCommand("InitTextureResource", [this, Resource = RenderResource.get()](FRHICommandListImmediate& Commands) {
			RenderThreadResource = Resource;
			Resource->InitResource(Commands);
			Resource->PublishTexture_RenderThread();
		});
		ResourceFence.BeginFence();
	}
}
