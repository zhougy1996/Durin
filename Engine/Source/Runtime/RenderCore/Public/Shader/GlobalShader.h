#pragma once

#include "CoreMinimal.h"
#include "RenderCoreAPI.h"
#include "Shader/ShaderBuildRequest.h"

#include "Shader/Shader.h"
#include "Shader/ShaderCookedLibrary.h"

namespace Durin
{
	class FGlobalShaderMap;
	class FGlobalShaderType;

	// Registers one exact Global Shader set for deterministic target inventory.
	class FGlobalShaderSetRegistration final
	{
	public:
		RENDERCORE_API FGlobalShaderSetRegistration(
			std::string_view Owner,
			std::string_view Name,
			EShaderRequestEligibility Eligibility,
			std::initializer_list<const FGlobalShaderType*> Types);
		[[nodiscard]] auto IsValid() const -> bool
		{
			return Registration.IsValid();
		}

	private:
		FShaderRequestRegistration Registration;
	};

	// Base class for fixed, non-Material shaders owned by the global shader map.
	class FGlobalShader : public FShader
	{
	public:
		using FShader::FShader;
	};

	class FGlobalShaderType final : public FShaderType
	{
	public:
		RENDERCORE_API FGlobalShaderType(
			std::string_view InName,
			std::string_view InVirtualShaderPath,
			EShaderFrequency InFrequency,
			std::string_view InEntryPoint,
			FShaderFactoryFunction InFactory,
			FShaderTypeCallbacks InTypeCallbacks,
			const FShaderParametersMetadata* InParametersMetadata = nullptr);

		RENDERCORE_API static auto GetTypeList()
			-> const std::vector<const FGlobalShaderType*>&;
	};

	template<typename ShaderType>
	auto ShouldCompileGlobalShaderPermutation(
		const FShaderPermutationParameters& Parameters) -> bool
	{
		if constexpr (requires { ShaderType::ShouldCompilePermutation(Parameters); })
			return ShaderType::ShouldCompilePermutation(Parameters);
		return true;
	}

#if DURIN_WITH_EDITOR
	template<typename ShaderType>
	auto ModifyGlobalShaderCompilationEnvironment(
		const FShaderPermutationParameters& Parameters,
		FShaderCompileOptions& Options) -> void
	{
		if constexpr (requires {
			ShaderType::ModifyCompilationEnvironment(Parameters, Options);
		})
			ShaderType::ModifyCompilationEnvironment(Parameters, Options);
	}
#endif
	template<typename ShaderType>
	auto MakeGlobalShaderType(
		std::string_view InName,
		std::string_view InVirtualShaderPath,
		EShaderFrequency InFrequency,
		std::string_view InEntryPoint,
		const FShaderParametersMetadata* InParametersMetadata = nullptr)
		-> FGlobalShaderType
	{
		static_assert(std::derived_from<ShaderType, FGlobalShader>);
		return FGlobalShaderType(
			InName,
			InVirtualShaderPath,
			InFrequency,
			InEntryPoint,
			&CreateDefaultShaderInstance<ShaderType>,
			{&ShouldCompileGlobalShaderPermutation<ShaderType>,
#if DURIN_WITH_EDITOR
				&ModifyGlobalShaderCompilationEnvironment<ShaderType>,
#endif
			},
			InParametersMetadata);
	}

	#define DURIN_DECLARE_GLOBAL_SHADER(ShaderClass, SuperClass, VirtualPathLiteral, FrequencyValue, EntryPointLiteral) \
		explicit ShaderClass(FShaderCompiledShaderInitializerType&& Initializer) \
			: SuperClass(std::move(Initializer)) \
		{ \
		} \
 \
		static auto GetParametersMetadata() -> const FShaderParametersMetadata* \
		{ \
			return GetShaderParametersMetadataOrNull<ShaderClass>(); \
		} \
 \
		static auto StaticType() -> FGlobalShaderType&; \
		static constexpr auto GlobalShaderVirtualPath() -> std::string_view { return VirtualPathLiteral; } \
		static constexpr auto GlobalShaderFrequency() -> EShaderFrequency { return FrequencyValue; } \
		static constexpr auto GlobalShaderEntryPoint() -> std::string_view { return EntryPointLiteral; }

	#define DURIN_IMPLEMENT_GLOBAL_SHADER(ShaderClass) \
		auto ShaderClass::StaticType() -> FGlobalShaderType& \
		{ \
			static FGlobalShaderType ShaderType = MakeGlobalShaderType<ShaderClass>( \
				#ShaderClass, ShaderClass::GlobalShaderVirtualPath(), \
				ShaderClass::GlobalShaderFrequency(), ShaderClass::GlobalShaderEntryPoint(), \
				ShaderClass::GetParametersMetadata()); \
			return ShaderType; \
		} \
		namespace { const FGlobalShaderType* const ShaderClass##_GlobalShaderRegistration = &ShaderClass::StaticType(); }

	template<typename ShaderType>
	class TShaderMapRef : public TShaderRef<ShaderType>
	{
	public:
		TShaderMapRef() = default;
		explicit TShaderMapRef(const FGlobalShaderMap& Map);

	private:
		explicit TShaderMapRef(std::shared_ptr<FShaderMapBase> InSection)
			: TShaderRef<ShaderType>(InSection ? static_cast<ShaderType*>(
				InSection->GetShader(&ShaderType::StaticType())) : nullptr)
			, Section(std::move(InSection)) {}
		std::shared_ptr<FShaderMapBase> Section;
	};

	class FGlobalShaderMap
	{
	public:
		template<typename ShaderType>
		auto GetShader() const -> TShaderMapRef<ShaderType> { return TShaderMapRef<ShaderType>(*this); }
		// Render thread. Retain the published section when caching a pipeline derived from it.
		RENDERCORE_API auto FindSection(const FGlobalShaderType& Type) const -> std::shared_ptr<FShaderMapBase>;
		auto HasShader(const FGlobalShaderType& Type) const -> bool { return PublishedShaders.contains(&Type); }
		// Any thread. A replacement in progress has no stable revision.
		auto GetPublicationRevision() const -> std::optional<uint64>
		{
			const auto Revision = PublicationRevision.load();
			if (Revision & 1) return std::nullopt;
			return Revision;
		}
		RENDERCORE_API auto ProcessCompilationResults_RenderThread() -> bool;
		RENDERCORE_API auto Shutdown_RenderThread() -> void;

#if DURIN_WITH_EDITOR
		using FSubmit = FShaderBuildHandle (*)(const FShaderCompileOptions&, FShaderBuildCompletion);
		RENDERCORE_API static void Compile(std::span<const FShaderRuntimeRequest> Requests, FSubmit Submit);
#else
		RENDERCORE_API static void Compile(std::span<const FShaderRuntimeRequest> Requests);
#endif
	private:
		template<typename ShaderType> friend class TShaderMapRef;
		struct FCompilation;
		std::atomic<uint64> PublicationRevision{0};
		std::shared_ptr<FCompilation> PendingCompilation;
		std::unordered_map<const FShaderType*, std::shared_ptr<FShaderMapBase>> PublishedShaders;
	};

	template<typename ShaderType>
	TShaderMapRef<ShaderType>::TShaderMapRef(const FGlobalShaderMap& Map)
		: TShaderMapRef(Map.FindSection(ShaderType::StaticType())) {}

	RENDERCORE_API auto GetGlobalShaderMap() -> FGlobalShaderMap&;

} // namespace Durin
