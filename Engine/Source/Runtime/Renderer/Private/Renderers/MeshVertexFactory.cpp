#include "Renderers/MeshVertexFactory.h"
#include "Renderers/MeshRendererShared.h"
#include "Rendering/StaticMeshBatchBinding.h"

namespace Durin::RendererPrivate
{
	namespace
	{
		template <bool bSpline>
		class TMeshVertexFactoryImplementation final : public FMeshVertexFactoryImplementation
		{
		public:
			auto GetType() const -> const FVertexFactoryType& override
			{
				if constexpr (bSpline) return GetSplineVertexFactoryShaderType();
				else return GetLocalVertexFactoryShaderType();
			}
			auto GetLayoutKey() const -> FXxHash64 override
			{
				if constexpr (bSpline) return FSplineMeshBatchBinding{}.GetLayoutKey();
				else return FStaticMeshBatchBinding{}.GetLayoutKey();
			}
			auto SupportsCachingMeshDrawCommands(const FVertexFactoryBinding& Binding) const -> bool override
			{
				if constexpr (!bSpline) return true;
				const auto* Spline = dynamic_cast<const FSplineMeshBatchBinding*>(&Binding);
				return Spline && Spline->UniformBuffer
					&& Spline->UniformBuffer->GetLifetimeUsage() == ERHIBufferLifetimeUsage::MultiFrame;
			}
			auto GetShaderType(uint32 Pass) const -> FShaderType* override
			{
				if (Pass > MaterialMeshPassShadow) return nullptr;
				if constexpr (bSpline)
					return &FSplineMeshVertexShader::StaticType();
				else
					return &FStaticMeshVertexShader::StaticType();
			}
		};

		auto RegistryMutex() -> std::mutex&
		{
			static std::mutex Mutex;
			return Mutex;
		}

		auto Registry() -> std::vector<std::shared_ptr<const FMeshVertexFactoryImplementation>>&
		{
			static std::vector<std::shared_ptr<const FMeshVertexFactoryImplementation>> Types{
				std::make_shared<TMeshVertexFactoryImplementation<false>>(),
				std::make_shared<TMeshVertexFactoryImplementation<true>>()};
			return Types;
		}
	}

	auto RegisterMeshVertexFactory(std::shared_ptr<const FMeshVertexFactoryImplementation> Implementation) -> bool
	{
		if (!Implementation || Implementation->GetLayoutKey().IsZero()) return false;
		const auto Key = Implementation->GetType().GetStableKey();
		if (Key.IsZero()) return false;
		std::lock_guard Lock(RegistryMutex());
		if (std::ranges::any_of(Registry(), [Key](const auto& Type) { return Type->GetType().GetStableKey() == Key; })) return false;
		Registry().push_back(std::move(Implementation));
		return true;
	}

	auto FindMeshVertexFactory(FXxHash64 FactoryKey) -> std::shared_ptr<const FMeshVertexFactoryImplementation>
	{
		std::lock_guard Lock(RegistryMutex());
		for (const auto& Type : Registry())
			if (Type->GetType().GetStableKey() == FactoryKey) return Type;
		return {};
	}
}
