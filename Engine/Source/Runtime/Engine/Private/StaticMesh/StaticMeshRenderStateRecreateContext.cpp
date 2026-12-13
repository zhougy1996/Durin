#include "StaticMesh/StaticMeshRenderStateRecreateContext.h"

#include "Components/StaticMeshComponent.h"
#include "Materials/ObjectCacheContext.h"
#include "StaticMesh/StaticMesh.h"

namespace Durin
{
	namespace
	{
		auto IsRegisteredForMesh(const DStaticMeshComponent* Component, const DStaticMesh* Mesh) -> bool
		{
			return Component && Component->IsRegistered() && Component->GetStaticMesh() == Mesh;
		}
	}

	FStaticMeshRenderStateRecreateContext::FStaticMeshRenderStateRecreateContext(
		DStaticMesh* StaticMesh)
		: StaticMeshHandle(StaticMesh)
	{
		if (!StaticMeshHandle.ResolveObjectPtr()) return;

		FObjectCacheContext Objects;
		for (auto* Component : Objects.GetStaticMeshComponents(StaticMesh))
			if (Component->IsRegistered()) ComponentHandles.emplace_back(Component);

		for (const auto& Handle : ComponentHandles)
		{
			auto* Component = Handle.ResolveObjectPtr();
			if (IsRegisteredForMesh(Component, StaticMesh))
				Component->DestroyRenderState();
		}
	}

	FStaticMeshRenderStateRecreateContext::~FStaticMeshRenderStateRecreateContext()
	{
		auto* StaticMesh = StaticMeshHandle.ResolveObjectPtr();
		if (!StaticMesh) return;

		for (const auto& Handle : ComponentHandles)
		{
			auto* Component = Handle.ResolveObjectPtr();
			if (IsRegisteredForMesh(Component, StaticMesh))
				Component->HandleStaticMeshRenderDataChanged();
		}
	}
} // namespace Durin
