#include "Components/SphereReflectionCaptureComponent.h"
#include "Asset/Load.h"
#include "DObject/Property.h"
#include "Engine/Actor.h"
#include "Rendering/ReflectionCaptureProxy.h"
#include "Rendering/SceneInterface.h"
#include "Texture/TextureCube.h"

namespace Durin
{
	DSphereReflectionCaptureComponent::DSphereReflectionCaptureComponent(const FObjectInitializer& ObjectInitializer)
		: Super(ObjectInitializer) {}

	auto DSphereReflectionCaptureComponent::OnRegister() -> void
	{
		Super::OnRegister();
		Publish();
	}

	auto DSphereReflectionCaptureComponent::OnUnregister() -> void
	{
		if (Proxy) GetRenderScene()->UpdateReflectionCapture(std::exchange(Proxy, nullptr), {});
		Super::OnUnregister();
	}

	auto DSphereReflectionCaptureComponent::OnOwnerVisibilityChanged() -> void { Publish(); }
	auto DSphereReflectionCaptureComponent::OnUpdateTransform() -> void { Super::OnUpdateTransform(); Publish(); }

	auto DSphereReflectionCaptureComponent::PostEditChangeProperty(const FPropertyChangedEvent& Event) -> void
	{
		Super::PostEditChangeProperty(Event);
		Publish();
	}

	auto DSphereReflectionCaptureComponent::Publish() -> void
	{
		if (!IsRegistered() || !GetRenderScene()) return;
		std::shared_ptr<const FReflectionCaptureProxy> Next;
		if (TextureCube && (!GetOwner() || !GetOwner()->IsHidden()) && InfluenceRadius > 0.f
			&& std::isfinite(InfluenceRadius) && Brightness >= 0.f && std::isfinite(Brightness))
		{
			if (GetAssetRuntimeConfiguration().RequiresCookedPayload()) TextureCube->BeginCachePlatformData();
			Next = std::make_shared<FReflectionCaptureProxy>(TextureCube->GetTextureReferenceRHI(),
				GetWorldLocation(), InfluenceRadius, Brightness, GetObjectPath());
		}
		if (Proxy || Next)
		{
			const auto* Previous = std::exchange(Proxy, Next.get());
			GetRenderScene()->UpdateReflectionCapture(Previous, std::move(Next));
		}
	}

	auto DSphereReflectionCaptureComponent::SetSource(DTextureCube* Value) -> void
	{
		if (TextureCube.Get() == Value) return;
		TextureCube = Value;
		MarkPackageDirty();
		Publish();
	}

	auto DSphereReflectionCaptureComponent::SetInfluenceRadius(float Value) -> void
	{
		if (InfluenceRadius == Value) return;
		InfluenceRadius = Value;
		MarkPackageDirty();
		Publish();
	}

	auto DSphereReflectionCaptureComponent::SetBrightness(float Value) -> void
	{
		if (Brightness == Value) return;
		Brightness = Value;
		MarkPackageDirty();
		Publish();
	}
}
