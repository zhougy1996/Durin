#include "WaterSurfaceComponent.h"

#include "WaterSurfaceResources.h"
#include "Components/PropertyEditValidation.h"
#include "DObject/Property.h"
#include "Logging/LogMacros.h"
#include "Materials/MaterialInterface.h"
#include "Math/Operations.h"
#include "Rendering/PrimitiveCustomData.h"
#include "Rendering/SceneInterface.h"
#include "Rendering/StaticMeshSceneProxy.h"
#include "RenderingThread.h"
#include "StaticMesh/StaticMeshResources.h"

namespace Durin
{
	namespace
	{
		static_assert(FWaterWaveData{}.size() <= PrimitiveCustomDataFloatCount);

		auto ResolveWaterSettings(const FWaterSurfaceSettings& Settings, const TSoftObjectPtr<DWaterWaves>& Source)
			-> std::expected<FResolvedWaterSurface, std::string>
		{
			FResolvedWaterSurface Effective{Settings};
			if (!Source.IsNull())
			{
				const auto* Asset = Source.LoadSynchronous();
				if (!Asset) return std::unexpected("Water Waves asset could not be loaded: " + Source.ToSoftObjectPath().ToString());
				const auto& Group = Asset->GetWaveGroup();
				if (!Group) return std::unexpected(Group.error());
				Effective.Amplitude = Group->BaseAmplitude;
				Effective.Wavelength = Group->BaseWavelength;
				Effective.Waves = Group->Waves;
			}
			if (auto Validation = ValidateWaterSurface(Effective); !Validation) return std::unexpected(Validation.error());
			return Effective;
		}

		auto AnchorWavesToWorld(FResolvedWaterSurface& Surface, const FTransform& Transform) -> void
		{
			const FVector3 LocalX = Math::RotateVector(Transform.Rotation, FVector3(1, 0, 0));
			const FVector3 LocalY = Math::RotateVector(Transform.Rotation, FVector3(0, 1, 0));
			const FVector3 Normal = Math::Cross(LocalX, LocalY);
			// Project a fixed world axis onto the water plane. A horizontal surface
			// uses world XY, and tilting the plane retains planar wave displacement.
			const FVector3 Reference = std::abs(Normal.x) < .99 ? FVector3(1, 0, 0) : FVector3(0, 1, 0);
			const FVector3 WaveX = Math::Normalize(Reference - Normal * Math::Dot(Reference, Normal));
			const FVector3 WaveY = Math::Cross(Normal, WaveX);
			Surface.WaveOrigin = {Math::Dot(Transform.Translation, LocalX), Math::Dot(Transform.Translation, LocalY)};
			Surface.WorldUnitsPerLocalUnit = float(Transform.Scale3D.x);
			for (auto& Wave : Surface.Waves)
			{
				const FVector3 WorldDirection = WaveX * Wave.Direction.x + WaveY * Wave.Direction.y;
				Wave.Direction = {Math::Dot(WorldDirection, LocalX), Math::Dot(WorldDirection, LocalY)};
			}
		}

		class FWaterSceneProxy final : public FStaticMeshSceneProxy
		{
		public:
			FWaterSceneProxy(std::shared_ptr<FStaticMeshRenderData> Geometry, FMaterialRenderProxyRef Material, const FWaterInstanceWaveData& Data)
				: FStaticMeshSceneProxy(Geometry.get(), std::vector{std::move(Material)}), Owner(std::move(Geometry))
			{
				static_assert(FWaterInstanceWaveData{}.size() <= PrimitiveCustomDataFloatCount);
				verify(InstanceData.Set(0, Data));
			}
			auto GetDefaultInstanceCustomData() const -> FPrimitiveCustomData override { return InstanceData; }
		private:
			// The ordinary StaticMesh proxy borrows geometry. Retain it through removal
			// so edits and unregister never retire resources still used by a draw.
			std::shared_ptr<FStaticMeshRenderData> Owner;
			FPrimitiveCustomData InstanceData;
		};
	}

	DWaterSurfaceComponent::DWaterSurfaceComponent(const FObjectInitializer& Initializer) : Super(Initializer)
	{
		SetCollisionEnabled(ECollisionEnabled::NoCollision);
		SetCastShadow(false);
		FSoftObjectPath Path;
		[[maybe_unused]] const bool bValidPath = FSoftObjectPath::TryCreate("/Plugins/Water/Materials/DefaultWater.DefaultWater", Path);
		check(bValidPath);
		DefaultMaterialAsset = std::move(Path);
		[[maybe_unused]] const bool bValidWaves = FSoftObjectPath::TryCreate("/Plugins/Water/Waves/DefaultWaterWaves.DefaultWaterWaves", Path);
		check(bValidWaves);
		WavesSource = std::move(Path);
	}

	auto DWaterSurfaceComponent::HasSupportedTransform() const -> bool
	{
		const auto& S = GetWorldTransform().Scale3D;
		return std::isfinite(S.x) && std::isfinite(S.y) && std::isfinite(S.z)
			&& S.x > 1.e-6 && std::abs(S.x - S.y) <= 1.e-8 * S.x && std::abs(S.x - S.z) <= 1.e-8 * S.x;
	}

	auto DWaterSurfaceComponent::SetSettings(const FWaterSurfaceSettings& Value) -> std::expected<void, std::string>
	{
		if (const auto Effective = ResolveWaterSettings(Value, WavesSource); !Effective)
			return std::unexpected(Effective.error());
		if (Settings == Value) return {};
		Settings = Value;
		MarkPackageDirty();
		RefreshSurface();
		return {};
	}

	auto DWaterSurfaceComponent::SetWaveAsset(DWaterWaves* Value) -> std::expected<void, std::string>
	{
		TSoftObjectPtr<DWaterWaves> Source;
		if (const auto Result = Source.TrySetObject(Value); !Result) return std::unexpected(ToString(Result.error()));
		if (WavesSource == Source) return {};
		if (const auto Effective = ResolveWaterSettings(Settings, Source); !Effective)
			return std::unexpected(Effective.error());
		WavesSource = std::move(Source);
		MarkPackageDirty();
		RefreshSurface();
		return {};
	}

	auto DWaterSurfaceComponent::BindWaveAsset(DWaterWaves* Asset) -> void
	{
		if (BoundWaveAsset.Get() == Asset && (Asset || !WaveAssetChangeHandle.IsValid())) return;
		if (auto* Previous = BoundWaveAsset.Get()) Previous->OnWavesChanged().Remove(WaveAssetChangeHandle);
		WaveAssetChangeHandle = {};
		BoundWaveAsset = Asset;
		if (Asset)
		{
			WaveAssetChangeHandle = Asset->OnWavesChanged().AddLambda([Weak = TWeakObjectPtr<DWaterSurfaceComponent>(this)] {
				if (auto* Component = Weak.Get()) Component->RefreshSurface();
			});
		}
	}

	auto DWaterSurfaceComponent::RefreshSurface() -> void
	{
		if (!IsRegistered()) return;
		// The replacement proxy publishes the new wave data with its grid and bounds.
		DestroyRenderState();
		SynchronizeSurface();
		MarkRenderStateDirty();
	}

	auto DWaterSurfaceComponent::SynchronizeSurface(bool bRebuildGeometry) -> void
	{
		auto Effective = ResolveWaterSettings(Settings, WavesSource);
		BindWaveAsset(WavesSource.Get());
		if (!Effective)
		{
			EffectiveSettings.reset();
			Geometry.reset();
			verify(SetCustomPrimitiveData(0, FWaterWaveData{}));
			Diagnostic = Effective.error();
			return;
		}
		if (!HasSupportedTransform())
		{
			EffectiveSettings.reset();
			Geometry.reset();
			Diagnostic = "Water supports positive uniform transform scale; use Extent to change its dimensions.";
			return;
		}
		Diagnostic.clear();
		AnchorWavesToWorld(*Effective, GetWorldTransform());
		const bool bScaleChanged = !EffectiveSettings || EffectiveSettings->WorldUnitsPerLocalUnit != Effective->WorldUnitsPerLocalUnit;
		EffectiveSettings = std::move(*Effective);
		verify(SetCustomPrimitiveData(0, PackWaterWaveData(*EffectiveSettings)));
		if (!GetRenderScene()) { Geometry.reset(); return; }
		if (Geometry && !bRebuildGeometry && !bScaleChanged) return;
		auto Data = MakeWaterGrid(*EffectiveSettings);
		Geometry = std::shared_ptr<FStaticMeshRenderData>(Data.release(), [](FStaticMeshRenderData* P) {
			EnqueueRenderCommand("ReleaseWaterGeometry", [Owner = std::shared_ptr<FStaticMeshRenderData>(P)](FRHICommandListImmediate&) {
				Owner->ReleaseResources();
			});
		});
		EnqueueRenderCommand("InitializeWaterGeometry", [Owner = Geometry](FRHICommandListImmediate& Commands) {
			if (!Owner->InitResources(Commands)) DURIN_ERROR("Water grid render-resource initialization failed.");
		});
	}

	auto DWaterSurfaceComponent::ResolveMaterial() -> FMaterialRenderProxyRef
	{
		const auto Feature = GetRenderScene() ? GetRenderScene()->GetFeatureLevel() : FSceneInterface::GetDefaultFeatureLevel();
		if (!LoadedDefaultMaterial && !Material && !GetMaterialOverride(0))
			LoadedDefaultMaterial = DefaultMaterialAsset.LoadSynchronous();
		if (auto* Asset = GetMaterial(0))
		{
			Diagnostic.clear();
			return Asset->GetRenderProxy(Feature);
		}
		constexpr std::string_view MissingMaterial = "Default Water material asset is unavailable; include /Plugins/Water/Materials/DefaultWater in the Cook.";
		if (Diagnostic != MissingMaterial) DURIN_ERROR("Water surface '{}': {}", GetObjectPath(), MissingMaterial);
		Diagnostic = MissingMaterial;
		return {};
	}

	auto DWaterSurfaceComponent::CreateSceneProxy() -> std::unique_ptr<FPrimitiveSceneProxy>
	{
		if (!HasSupportedTransform())
		{
			Diagnostic = "Water supports positive uniform transform scale; use Extent to change its dimensions.";
			return {};
		}
		if (!Geometry) SynchronizeSurface();
		if (!Geometry) return {};
		auto Proxy = ResolveMaterial();
		if (!Proxy) return {};
		return std::make_unique<FWaterSceneProxy>(Geometry, std::move(Proxy), PackWaterInstanceWaveData(*EffectiveSettings));
	}

	auto DWaterSurfaceComponent::OnRegister() -> void
	{
		SynchronizeSurface();
		Super::OnRegister();
	}
	auto DWaterSurfaceComponent::OnUnregister() -> void
	{
		Super::OnUnregister();
		BindWaveAsset(nullptr);
		Geometry.reset();
		EffectiveSettings.reset();
		LoadedDefaultMaterial = nullptr;
	}
	auto DWaterSurfaceComponent::OnUpdateTransform() -> void
	{
		if (IsRegistered()) DestroyRenderState();
		Super::OnUpdateTransform();
		if (IsRegistered())
		{
			SynchronizeSurface(false);
			MarkRenderStateDirty();
		}
	}
	auto DWaterSurfaceComponent::GetMaterialIndex(FName Name) const -> std::optional<uint32>
	{ return Name == FName("Water") ? std::optional<uint32>(0) : std::nullopt; }
	auto DWaterSurfaceComponent::GetDefaultMaterial(uint32 Index) const -> DMaterialInterface*
	{ return Index == 0 ? (Material ? Material.Get() : LoadedDefaultMaterial.Get()) : nullptr; }
	auto DWaterSurfaceComponent::BuildMaterialRenderProxyBindingUpdate(FMaterialRenderProxyBindingUpdate& Update) -> bool
	{
		Update.SlotIndex = 0; Update.MaterialProxy = ResolveMaterial();
		return bool(Update.MaterialProxy);
	}

	auto DWaterSurfaceComponent::PreEditChangeProperty(FPropertyEditProposal& Proposal) -> std::expected<void, FObjectValidationError>
	{
		if (auto E = Super::PreEditChangeProperty(Proposal); !E) return E;
		if (Proposal.MemberProperty && Proposal.MemberProperty->NamePrivate == FName("Settings")
			&& Proposal.DraftRootProperty == Proposal.MemberProperty && Proposal.DraftRootContainer)
		{
			const auto* Candidate = Proposal.DraftRootProperty->ContainerPtrToValuePtr<FWaterSurfaceSettings>(Proposal.DraftRootContainer, Proposal.DraftRootArrayIndex);
			if (const auto Effective = ResolveWaterSettings(*Candidate, WavesSource); !Effective)
				return RejectEnginePropertyEdit(*this, Proposal, Effective.error());
		}
		if (Proposal.MemberProperty && Proposal.MemberProperty->NamePrivate == FName("WavesSource")
			&& Proposal.DraftRootProperty == Proposal.MemberProperty && Proposal.DraftRootContainer)
		{
			const auto& Candidate = *Proposal.DraftRootProperty->ContainerPtrToValuePtr<TSoftObjectPtr<DWaterWaves>>(
				Proposal.DraftRootContainer, Proposal.DraftRootArrayIndex);
			if (const auto Effective = ResolveWaterSettings(Settings, Candidate); !Effective)
				return RejectEnginePropertyEdit(*this, Proposal, Effective.error());
		}
		return {};
	}
	auto DWaterSurfaceComponent::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		Super::PostEditChangeProperty(Event);
		if (!Event.MemberProperty || Event.MemberProperty->NamePrivate == FName("Settings")
			|| Event.MemberProperty->NamePrivate == FName("WavesSource"))
		{
			RefreshSurface();
			return;
		}
		MarkRenderStateDirty();
	}
	auto DWaterSurfaceComponent::ValidateLoadedObjectGraph(const FObjectGraphLoadContext& Context) const -> std::expected<void, FObjectValidationError>
	{
		if (auto E = Super::ValidateLoadedObjectGraph(Context); !E) return E;
		if (auto E = ValidateWaterSurface(FResolvedWaterSurface{Settings}); !E) return RejectLoadedObjectGraph(GetObjectPath(), E.error());
		return {};
	}
	auto DWaterSurfaceComponent::QuerySurface(FVector3 Point, double Seconds) const -> std::optional<FWaterSurfaceSample>
	{
		if (!HasSupportedTransform() || !std::isfinite(Point.x) || !std::isfinite(Point.y) || !std::isfinite(Point.z)) return {};
		const auto M = GetWorldTransform().ToMatrix();
		const FVector3 Local(Math::Inverse(M) * FVector4(Point, 1));
		const auto Query = [&](const FResolvedWaterSurface& Effective) { return QueryWaterSurface(Effective, FVector2(Local), float(Seconds)); };
		std::optional<FWaterSurfaceSample> Result;
		if (IsRegistered())
		{
			if (EffectiveSettings) Result = Query(*EffectiveSettings);
		}
		else if (auto Effective = ResolveWaterSettings(Settings, WavesSource))
		{
			AnchorWavesToWorld(*Effective, GetWorldTransform());
			Result = Query(*Effective);
		}
		if (!Result) return {};
		Result->Position = FVector3(M * FVector4(Result->Position, 1));
		Result->Normal = Math::RotateVector(GetWorldTransform().Rotation, Result->Normal);
		return Result;
	}
}
