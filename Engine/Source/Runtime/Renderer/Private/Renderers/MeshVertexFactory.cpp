#include "Renderers/MeshVertexFactory.h"
#include "Renderers/MeshRendererShared.h"
#include "Rendering/StaticMeshBatchBinding.h"
#include "Shader/ShaderCookedLibrary.h"

namespace Durin::RendererPrivate
{
	namespace
	{
		template <typename TShader, bool bSpline>
		class TMeshVertexShaderBinding final : public FMeshVertexShaderBinding
		{
		public:
			explicit TMeshVertexShaderBinding(TMaterialShaderRef<TShader> InShader) : Shader(std::move(InShader)) {}
			auto GetReflection() const -> const FShaderReflectionData* override { return Shader ? &Shader.GetShader()->GetReflection() : nullptr; }
			auto GetAcceptedParameterBindings() const -> std::span<const FMaterialShaderBinding> override
			{ return Shader ? Shader.GetShader()->GetAcceptedParameterBindings() : std::span<const FMaterialShaderBinding>{}; }
			auto GetRHIShader(bool bRequired) const -> FRHIShader* override
			{
				return Shader.GetRHIShader(bRequired);
			}
			auto Prepare(FRHICommandListImmediate& CommandList,
				const FRHIUniformBufferRange& Transform,
				const FVertexFactoryBinding& Binding) const -> FMeshDrawShaderBindings override
			{
				typename TShader::FParameters Parameters;
				// Scene resources are supplied by pass composition.
				if constexpr (bSpline)
				{
					const auto* Spline = dynamic_cast<const FSplineMeshBatchBinding*>(&Binding);
					if (!Spline || Spline->GetLayoutKey() != FSplineMeshBatchBinding{}.GetLayoutKey()) return {};
					const auto Uniform = MakeSplineMeshUniform(Spline->DynamicData.Params);
					if (!Spline->UniformBuffer) Spline->UniformBuffer = FUniformBuffer::Create();
					if (!Spline->UniformBuffer->Update(CommandList, std::as_bytes(std::span(&Uniform, 1)))) return {};
					Parameters.SplineMesh = Spline->UniformBuffer->GetRange();
				}
				else if (Binding.GetLayoutKey() != FStaticMeshBatchBinding{}.GetLayoutKey()) return {};
				return RendererPrivate::PrepareMeshVertexFactoryParameters(Shader, Parameters);
			}
		private:
			TMaterialShaderRef<TShader> Shader;
		};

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
			auto SupportsGPUScene() const -> bool override { return true; }
			auto UsesGeneratedMaterialVertexStage(uint32 Pass) const -> bool override
			{
				return GetShaderType(Pass) != nullptr;
			}
			auto GetShaderType(uint32 Pass) const -> FShaderType* override
			{
				if (Pass > MaterialMeshPassShadow) return nullptr;
				if constexpr (bSpline)
					return &FSplineMeshVertexShader::StaticType();
				else
					return &FStaticMeshVertexShader::StaticType();
			}
			auto Resolve(const FMaterialShaders& Shaders, uint32 Pass) const
				-> std::shared_ptr<const FMeshVertexShaderBinding> override
			{
				using TShader = std::conditional_t<bSpline, FSplineMeshVertexShader, FStaticMeshVertexShader>;
				TMaterialShaderRef<TShader> Shader;
				if (!GetShaderType(Pass) || !Shaders.TryGetShader(EShaderFrequency::Vertex, Shader)) return {};
				return std::make_shared<TMeshVertexShaderBinding<TShader, bSpline>>(std::move(Shader));
			}
		};

		auto RegistryMutex() -> std::mutex&
		{
			static std::mutex Mutex;
			return Mutex;
		}

		struct FRegisteredFactory
		{
			std::shared_ptr<const FMeshVertexFactoryImplementation> Implementation;
			std::vector<FShaderRequestRegistration> Requests;
		};

		auto MakeRegistration(std::shared_ptr<const FMeshVertexFactoryImplementation> Implementation)
			-> FRegisteredFactory
		{
			FRegisteredFactory Result;
			for (uint32 Pass = MaterialMeshPassForward;
				Pass <= MaterialMeshPassShadow; ++Pass)
			{
				const FShaderType* Shader = Implementation->GetShaderType(Pass);
				if (!Shader) continue;
				FShaderRuntimeRequest Request;
				Request.Category = EShaderRuntimeRequestCategory::FeatureProgram;
				Request.Owner = "MeshVertexFactory";
				Request.Name = Implementation->GetRuntimeRequestName(Pass);
				FShaderRequestRegistration Registration;
				const auto RegistrationResult = RegisterShaderRuntimeRequest(std::move(Request),
					EShaderRequestEligibility::GameAndEditor, Registration, std::span(&Shader, 1));
				if (!RegistrationResult) return {};
				Result.Requests.push_back(std::move(Registration));
			}
			if (!Result.Requests.empty()) Result.Implementation = std::move(Implementation);
			return Result;
		}

		auto Registry() -> std::vector<FRegisteredFactory>&
		{
			static std::vector<FRegisteredFactory> Types = [] {
				std::vector<FRegisteredFactory> Result;
				Result.push_back(MakeRegistration(std::make_shared<TMeshVertexFactoryImplementation<false>>()));
				Result.push_back(MakeRegistration(std::make_shared<TMeshVertexFactoryImplementation<true>>()));
				requiref(Result[0].Implementation && Result[1].Implementation, "Built-in mesh factories must register before shader inventory freeze.");
				return Result;
			}();
			return Types;
		}
		// Library initialization contributes built-ins even when no frame is rendered.
		const bool bRegisteredBuiltins = !Registry().empty();
	}

	auto RegisterMeshVertexFactory(std::shared_ptr<const FMeshVertexFactoryImplementation> Implementation) -> bool
	{
		if (!Implementation || Implementation->GetLayoutKey().IsZero()) return false;
		const auto Key = Implementation->GetType().GetStableKey();
		if (Key.IsZero()) return false;
		std::lock_guard Lock(RegistryMutex());
		if (std::ranges::any_of(Registry(), [Key](const auto& Type) { return Type.Implementation->GetType().GetStableKey() == Key; })) return false;
		auto Registration = MakeRegistration(std::move(Implementation));
		if (!Registration.Implementation) return false;
		Registry().push_back(std::move(Registration));
		return true;
	}

	auto FindMeshVertexFactory(FXxHash64 FactoryKey) -> std::shared_ptr<const FMeshVertexFactoryImplementation>
	{
		std::lock_guard Lock(RegistryMutex());
		for (const auto& Type : Registry())
			if (Type.Implementation->GetType().GetStableKey() == FactoryKey) return Type.Implementation;
		return {};
	}
}
