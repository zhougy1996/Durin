#include "Thumbnail/ThumbnailManager.h"
#include "Profiling/Profiling.h"
#include "DObject/Package.h"
#include "DObject/ObjectDelegates.h"

#include "Thumbnail/AssetThumbnailPool.h"
#include "Thumbnail/ThumbnailRenderer.h"
#include "Thumbnail/ThumbnailDrawContext.h"
#include "DynamicRHI.h"
#include "Templates/GuardValue.h"
#include "DObject/StrongObjectPtr.h"
#include "DObject/ObjectLifecycle.h"
#include "DObject/Class.h"
#include "DObject/DObjectGlobals.h"

namespace Durin
{
	namespace ThumbnailPrivate
	{
		struct DThumbnailManagerState
		{
			struct FEntry
			{
				DClass* ClassNeedingThumbnail = nullptr;
				TStrongObjectPtr<DThumbnailRenderer> Renderer;
				TStrongObjectPtr<DObject> LoadedOverride;
			};

			std::unordered_map<std::string, FEntry> Renderers;
			std::vector<FAssetThumbnailPool*> Pools;
			auto RetireRenderer(std::string_view AssetClassName) -> void
			{
				for (auto* Pool : Pools) Pool->InvalidateRenderer(AssetClassName);
			}

			std::vector<TWeakObjectPtr<DObject>> DirtyThumbnails;
			FDelegateHandle PropertyChanged;
			auto OnObjectPropertyChanged(DObject& Object, const FPropertyChangedEvent& Event) -> void
			{
				if ((Event.ChangeType & EPropertyChangeType::Interactive) || Object.IsTemplateObject()
					|| Object.HasAnyObjectFlags(EObjectFlags::Transient)) return;
				auto* Asset = &Object;
				while (Asset->GetOuter() && !Cast<DPackage>(Asset->GetOuter()))
					Asset = Asset->GetOuter();
				const auto* Package = Cast<DPackage>(Asset->GetOuter());
				if (!Package || !Package->IsAssetPackage() || Package->IsGraphPrivate()
					|| !std::ranges::contains(Package->GetTopLevelAssets(), Asset)) return;
#if DURIN_WITH_EDITORONLY_DATA
				if (Package->HasThumbnailMap() && Package->GetThumbnailMap().contains(Asset->GetName()))
				{
					std::erase_if(DirtyThumbnails, [](const auto& Item) { return !Item.IsValid(); });
					if (!std::ranges::contains(DirtyThumbnails, Asset, &TWeakObjectPtr<DObject>::Get))
						DirtyThumbnails.emplace_back(Asset);
				}
#endif
				FTopLevelAssetPath Path;
				if (FTopLevelAssetPath::TryCreate(Asset->GetObjectPath(), Path))
					for (auto* Pool : Pools) Pool->OnThumbnailDirtied(Path);
			}

			bool bPreparingForSave = false;
			bool bShuttingDown = false;
		};
	} // namespace ThumbnailPrivate

	namespace
	{
		auto RemoveRendererRegistration(
			const std::shared_ptr<ThumbnailPrivate::DThumbnailManagerState>& State,
			std::string_view AssetClassName, DObject* ExpectedRenderer) -> bool
		{
			if (!State || !ExpectedRenderer) return false;
			const auto It = State->Renderers.find(std::string(AssetClassName));
			if (It == State->Renderers.end() || It->second.Renderer.Get() != ExpectedRenderer) return false;
			auto Entry = std::move(It->second);
			const std::string Name = It->first;
			State->Renderers.erase(It);
			State->RetireRenderer(Name);
			return true;
		}

		auto RegisterRenderer(
			const std::shared_ptr<ThumbnailPrivate::DThumbnailManagerState>& State,
			TStrongObjectPtr<DThumbnailRenderer> Renderer, std::string AssetClassName) -> bool
		{
			if (State->bShuttingDown)
			{
				return false;
			}
			if (!Renderer)
			{
				return false;
			}
			if (AssetClassName.empty() || State->Renderers.contains(AssetClassName)) return false;
			State->Renderers.emplace(
				std::move(AssetClassName),
				ThumbnailPrivate::DThumbnailManagerState::FEntry{
					.Renderer = std::move(Renderer)});
			return true;
		}
	} // namespace

	FThumbnailRendererRegistrationHandle::FThumbnailRendererRegistrationHandle(
		std::weak_ptr<ThumbnailPrivate::DThumbnailManagerState> InState,
		std::string InAssetClassName, DThumbnailRenderer* InRenderer)
		: State(std::move(InState)), AssetClassName(std::move(InAssetClassName)), Renderer(InRenderer) {}

	FThumbnailRendererRegistrationHandle::~FThumbnailRendererRegistrationHandle()
	{
		Reset();
	}

	FThumbnailRendererRegistrationHandle::FThumbnailRendererRegistrationHandle(
		FThumbnailRendererRegistrationHandle&& Other) noexcept
		: State(std::move(Other.State))
		, AssetClassName(std::exchange(Other.AssetClassName, {}))
		, Renderer(std::exchange(Other.Renderer, {}))
	{
	}

	auto FThumbnailRendererRegistrationHandle::operator=(
		FThumbnailRendererRegistrationHandle&& Other) noexcept
		-> FThumbnailRendererRegistrationHandle&
	{
		if (this == &Other) return *this;
		Reset();
		State = std::move(Other.State);
		AssetClassName = std::exchange(Other.AssetClassName, {});
		Renderer = std::exchange(Other.Renderer, {});
		return *this;
	}

	auto FThumbnailRendererRegistrationHandle::Reset() -> void
	{
		if (AssetClassName.empty()) return;
		if (const std::shared_ptr RegistryState = State.lock())
			RemoveRendererRegistration(RegistryState, AssetClassName, Renderer.Get());
		State.reset();
		AssetClassName.clear();
		Renderer = nullptr;
	}

	DThumbnailManager::DThumbnailManager()
		: State(std::make_shared<ThumbnailPrivate::DThumbnailManagerState>())
	{
		State->PropertyChanged = OnObjectPropertyChanged().AddRaw(State.get(), &ThumbnailPrivate::DThumbnailManagerState::OnObjectPropertyChanged);
	}

	DThumbnailManager::~DThumbnailManager()
	{
		Shutdown();
	}

	auto DThumbnailManager::RegisterCustomRenderer(DClass* AssetClass, DClass* RendererClass)
		-> FThumbnailRendererRegistrationHandle
	{
		if (!AssetClass || !AssetClass->IsChildOf(DObject::StaticClass())
			|| !CanConstructObjectOfClass(RendererClass, DThumbnailRenderer::StaticClass()))
			return {};
		if (State->bShuttingDown) return {};
		const auto Name = AssetClass->GetQualifiedName().ToString();
		if (State->Renderers.contains(Name)) return {};
		TStrongObjectPtr<DThumbnailRenderer> Renderer(static_cast<DThumbnailRenderer*>(NewObject(RendererClass, GetTransientPackage(), NAME_None, EObjectFlags::Transient)));
		return RegisterRendererInstance(Renderer.Get(), Name, AssetClass);
	}

	auto DThumbnailManager::RegisterRendererInstance(DThumbnailRenderer* Renderer, std::string AssetClassName, DClass* AssetClass)
		-> FThumbnailRendererRegistrationHandle
	{
		if (!Renderer || !IsValid(Renderer) || !Renderer->GetClass()->IsChildOf(DThumbnailRenderer::StaticClass()))
			return {};
		const bool bRegistered = RegisterRenderer(State, TStrongObjectPtr<DThumbnailRenderer>(Renderer), AssetClassName);
		if (!bRegistered) return {};
		State->Renderers.at(AssetClassName).ClassNeedingThumbnail = AssetClass;
		return FThumbnailRendererRegistrationHandle(State, std::move(AssetClassName), Renderer);
	}

	auto DThumbnailManager::GetRenderingInfo(DClass* AssetClass) const -> std::optional<FThumbnailRenderingInfo>
	{
		if (!AssetClass) return std::nullopt;
		const auto It = State->Renderers.find(AssetClass->GetQualifiedName().ToString());
		if (It == State->Renderers.end()) return std::nullopt;
		FThumbnailRenderingInfo Info;
		Info.RendererClassName = It->second.Renderer->GetClass()->GetQualifiedName().ToString();
		Info.AssetClassName = AssetClass->GetQualifiedName().ToString();
		Info.ClassNeedingThumbnail = It->second.ClassNeedingThumbnail;
		Info.RendererClass = It->second.Renderer->GetClass();
		Info.Renderer = It->second.Renderer.Get();
		return Info;
	}

	auto DThumbnailManager::UnregisterCustomRenderer(DClass* AssetClass) -> bool
	{
		return AssetClass && UnregisterRendererName(AssetClass->GetQualifiedName().ToString());
	}

	auto DThumbnailManager::UnregisterRendererName(std::string_view AssetClassName) -> bool
	{
		const auto It = State->Renderers.find(std::string(AssetClassName));
		return It != State->Renderers.end() && RemoveRendererRegistration(State, It->first, It->second.Renderer.Get());
	}

	auto DThumbnailManager::Find(std::string_view AssetClassName) const -> DThumbnailRenderer*
	{
		const auto It = State->Renderers.find(std::string(AssetClassName));
		return It == State->Renderers.end() ? nullptr : It->second.Renderer.Get();
	}


	auto DThumbnailManager::AttachPool(FAssetThumbnailPool* Pool) -> void { State->Pools.push_back(Pool); }
	auto DThumbnailManager::DetachPool(FAssetThumbnailPool* Pool) -> void { std::erase(State->Pools, Pool); }
	auto DThumbnailManager::SetLoadedObjectOverride(std::string_view Name, DObject* Object) -> void
	{
		State->Renderers.at(std::string(Name)).LoadedOverride = TStrongObjectPtr<DObject>(Object);
	}
	auto DThumbnailManager::GetLoadedObjectOverride(std::string_view Name) const -> DObject*
	{
		const auto It = State->Renderers.find(std::string(Name));
		return It == State->Renderers.end() ? nullptr : It->second.LoadedOverride.Get();
	}

	auto DThumbnailManager::Shutdown() -> void
	{
		if (State->bShuttingDown) return;
		State->bShuttingDown = true;
		OnObjectPropertyChanged().Remove(State->PropertyChanged);
		ReleasePreviewResources();
		while (!State->Renderers.empty())
			RemoveRendererRegistration(State, State->Renderers.begin()->first, State->Renderers.begin()->second.Renderer.Get());
	}

	auto DThumbnailManager::ReleasePreviewResources() -> void
	{
		ResetSharedPool();
		// Captures borrow renderer scenes. Retire every pool before releasing scenes,
		// including pools whose consumers keep them alive beyond editor PreExit.
		for (auto* Pool : State->Pools) Pool->Clear();
		for (const auto& [Name, Entry] : State->Renderers)
			Entry.Renderer->ReleasePreviewScene();
	}

	auto DThumbnailManager::IsShuttingDown() const -> bool
	{
		return State->bShuttingDown;
	}

	auto DThumbnailManager::Num() const -> size_t
	{
		return State->Renderers.size();
	}

	auto DThumbnailManager::GetSharedPool() -> FAssetThumbnailPool&
	{
		check(!State->bShuttingDown);
		if (!SharedPool) SharedPool = std::make_unique<FAssetThumbnailPool>(
			*this, FAssetThumbnailBudgets{.bPreGenerateOnAssetChanges = true});
		return *SharedPool;
	}

	auto DThumbnailManager::ResetSharedPool() -> void
	{
		if (!SharedPool) return;
		SharedPool->Clear();
		SharedPool.reset();
	}

	auto DThumbnailManager::PrepareThumbnailsForSave(DPackage& Package) -> void
	{
		DURIN_PROFILE_CPU_ZONE_NAMED("Thumbnail.Save.Prepare");
#if DURIN_WITH_EDITORONLY_DATA
		if (!GDynamicRHI || State->bShuttingDown || State->bPreparingForSave || State->Renderers.empty()) return;
		const TGuardValue Preparing(State->bPreparingForSave, true);
		// Publishing pending render resources can run game-thread callbacks.
		std::vector<TStrongObjectPtr<DObject>> Assets;
		for (auto* Asset : Package.GetTopLevelAssets()) Assets.emplace_back(Asset);
		for (const auto& Owner : Assets)
		{
			auto* Asset = Owner.Get();
			if (!IsValid(Asset) || Asset->GetOuter() != &Package) continue;
			const auto ClassName = Asset->GetClass()->GetQualifiedName().ToString();
			TStrongObjectPtr<DThumbnailRenderer> Renderer(Find(ClassName));
			if (!Renderer || !Renderer->CanVisualizeAsset(Asset)) continue;
			const auto Name = Asset->GetName();
			if (Package.HasThumbnailMap())
			{
				const auto& Map = Package.GetThumbnailMap();
				const auto It = Map.find(Name);
				if (It != Map.end() && !It->second.CompressedImageData.empty() &&
					!std::ranges::contains(State->DirtyThumbnails, Asset, &TWeakObjectPtr<DObject>::Get)) continue;
			}

			FObjectThumbnail Thumbnail;
			if (!FThumbnailDrawContext::GenerateForSave(*Renderer.Get(), *Asset, Thumbnail)) continue;
			if (!IsValid(Asset) || Asset->GetOuter() != &Package || Asset->GetName() != Name || Find(ClassName) != Renderer.Get()) continue;
			if (!Package.HasThumbnailMap()) Package.SetThumbnailMap(std::make_unique<FThumbnailMap>());
			Package.AccessThumbnailMap().insert_or_assign(Name, std::move(Thumbnail));
			std::erase_if(State->DirtyThumbnails, [Asset](const auto& Item) { return Item.Get() == Asset; });
		}
#endif
	}

	auto GetDefaultThumbnailManager()
		-> DThumbnailManager&
	{
		static DThumbnailManager Registry;
		return Registry;
	}

} // namespace Durin
