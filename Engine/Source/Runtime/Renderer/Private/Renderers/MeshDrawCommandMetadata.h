#pragma once

#include "CoreMinimal.h"
#include "RendererAPI.h"
#include "RHIResources.h"

namespace Durin
{
	enum class EMaterialBlendMode : uint8;
	struct FGeometryDrawRange;
	struct FMeshBatch;

	enum class EMeshBasePass : uint8
	{
		Opaque,
		Masked,
		Translucent,
	};

	namespace RendererPrivate
	{
		enum class EMeshInstanceSource : uint8 { Primitive, SceneRow, SceneRange };
		enum class EMeshInstanceCulling : uint8 { None, Optional, Required };

		RENDERER_API auto GetMeshInstanceSource(const FMeshBatch& Mesh) -> EMeshInstanceSource;

		// Shared geometry constraint. Storage sharing and run formation have separate policies.
		inline auto HasSingleInstanceGeometry(uint32 Count, const FVertexDeclarationElementList& Elements) -> bool
		{
			return Count == 1 && std::ranges::none_of(Elements, [](const auto& Element) {
				return Element.InputRate == FRHIVertexElementIdentity::EInputRate::Instance;
			});
		}

		// Per source, independent of the view and of any shared command destination.
		struct FMeshDrawCommandMetadata
		{
			uint32 InstanceCount = 1;
			EMeshBasePass BasePass = EMeshBasePass::Opaque;
			bool bSpline = false;
			bool bSupportsGBuffer = false;
			bool bSupportsDynamicInstancing = false;
			EMeshInstanceCulling Culling = EMeshInstanceCulling::None;

			auto SupportsInstanceCulling() const -> bool { return Culling != EMeshInstanceCulling::None; }
			RENDERER_API static auto Build(const FGeometryDrawRange& Draw, const FVertexDeclarationElementList& Elements,
				EMaterialBlendMode Blend, EMeshInstanceSource Source, bool bSpline, bool bSupportsGBuffer)
				-> FMeshDrawCommandMetadata;
		};
	}
}
