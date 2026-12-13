#include "StaticMesh/StaticMeshRenderStateRecreateContext.h"

#include "Components/StaticMeshComponent.h"
#include "DObject/DObjectArray.h"
#include "DObject/ObjectLifecycle.h"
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

		for (DObject* Object : GDObjectArray.Snapshot(EObjectQueryScope::LiveOnly))
		{
			auto* Component = Cast<DStaticMeshComponent>(Object);
			if (IsValid(Component) && IsRegisteredForMesh(Component, StaticMesh))
				ComponentHandles.emplace_back(Component);
		}
		std::ranges::sort(ComponentHandles);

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
