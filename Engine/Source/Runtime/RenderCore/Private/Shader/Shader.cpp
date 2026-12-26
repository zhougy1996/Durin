#include "Shader/Shader.h"
#include "VertexFactory.h"
#include "Shader/ShaderParameterSchema.h"
#include "ShaderParameterSchemaInternal.h"

namespace Durin
{
	namespace
	{
		class FShaderTypeRegistry
		{
		public:
			auto Register(const FShaderType* ShaderType) -> void
			{
				checkf(ShaderType, "Shader type must be valid");
				const FName TypeName = ShaderType->GetFName();
				const auto FoundIt = std::ranges::find_if(ShaderTypes, [TypeName](const FShaderType* ExistingType) {
					return ExistingType && ExistingType->GetFName() == TypeName;
				});
				checkf(FoundIt == ShaderTypes.end(), "Duplicate shader type registration: {}", TypeName.ToString());
				ShaderTypes.push_back(ShaderType);
			}

			auto Unregister(const FShaderType* ShaderType) -> void
			{
				const auto FoundIt = std::ranges::find(ShaderTypes, ShaderType);
				if (FoundIt != ShaderTypes.end())
				{
					ShaderTypes.erase(FoundIt);
				}
			}

			auto GetTypeList() const -> const std::vector<const FShaderType*>&
			{
				return ShaderTypes;
			}

		private:
			std::vector<const FShaderType*> ShaderTypes;
		};

		auto GetShaderTypeRegistry() -> FShaderTypeRegistry&
		{
			static FShaderTypeRegistry Registry;
			return Registry;
		}

	} // namespace

	FShaderType::FShaderType(
		std::string_view InName,
		std::string_view InVirtualShaderPath,
		EShaderFrequency InFrequency,
		std::string_view InEntryPoint,
		std::string_view InDebugName,
		FShaderFactoryFunction InFactory,
		FShouldCompilePermutationFunction InShouldCompilePermutation,
		FModifyCompilationEnvironmentFunction InModifyCompilationEnvironment,
		const FShaderParametersMetadata* InParametersMetadata, EShaderTypeCategory InCategory
	)
		: Name(InName)
		, TypeName(Name)
		, VirtualShaderPath(InVirtualShaderPath)
		, Frequency(InFrequency)
		, EntryPoint(InEntryPoint)
		, DebugName(InDebugName.empty() ? InName : InDebugName)
		, ParametersMetadata(InParametersMetadata)
		, Category(InCategory)
		, Factory(InFactory ? InFactory : &CreateDefaultShaderInstance<FShader>)
		, ShouldCompilePermutationFn(InShouldCompilePermutation)
		, ModifyCompilationEnvironmentFn(InModifyCompilationEnvironment)
	{
		if (ParametersMetadata)
		{
			auto Schema = Private::BuildRegisteredShaderParameterSchema(*ParametersMetadata, ParameterHostBindings);
			if (Schema) ParameterSchema = std::make_unique<const FShaderParameterSchema>(std::move(*Schema));
			else ParameterSchemaError = Schema.error();
		}
		GetShaderTypeRegistry().Register(this);
	}

	auto FShaderType::GetParameterSchemaIdentity() const -> std::expected<FXxHash128, std::string>
	{
		if (!ParameterSchemaError.empty()) return std::unexpected(ParameterSchemaError);
		return ParameterSchema ? ParameterSchema->Identity : FXxHash128{};
	}

	auto FShaderType::BindVertexFactory(const FVertexFactoryType& FactoryType) -> void
	{
		check(Category == EShaderTypeCategory::MeshMaterial && Frequency == EShaderFrequency::Vertex);
		check(!BoundFactory && !FactoryType.VertexShader);
		BoundFactory = &FactoryType;
		FactoryType.VertexShader = this;
	}

	FShaderType::~FShaderType()
	{
		if (BoundFactory) BoundFactory->VertexShader = nullptr;
		GetShaderTypeRegistry().Unregister(this);
	}

	auto FShaderType::CreateShaderInstance(FShaderMapBase* ShaderMap, std::shared_ptr<const FShaderReflectionData> Reflection,
		uint32 ResourceIndex, uint32 PermutationId, const FVertexFactoryType* FactoryType, const FParameters* Parameters) const
		-> std::expected<std::unique_ptr<FShader>, std::string>
	{
		const bool Material = Category == EShaderTypeCategory::Material || Category == EShaderTypeCategory::MeshMaterial;
		if (!Reflection || Material != bool(Parameters) || (bool(FactoryType) != (Category == EShaderTypeCategory::MeshMaterial)))
			return std::unexpected("Shader construction data does not match the registered category");
		// A material schema includes generated fields beyond the registered C++ projection.
		if (!Parameters && !ParameterSchemaError.empty()) return std::unexpected(ParameterSchemaError);
		auto Map = !Parameters && ParameterSchema
			? Private::BuildShaderParameterMapFromCanonicalSchema(*ParameterSchema, Frequency, *Reflection)
			: FShaderParameterMap::FromReflection(*Reflection);
		if (!Map) return std::unexpected(Map.error());
		FShaderParameterBindings Bound;
		if (Parameters)
		{
			if (auto Result = Bound.Bind(ParametersMetadata, *Map); !Result) return std::unexpected(Result.error());
			if (auto Result = Parameters->Validate(*Map, Bound.GetResources(), Category); !Result) return std::unexpected(Result.error());
		}
		else Bound.BindRegistered(ParameterHostBindings, *Map);

		auto Shader = Factory({this, ShaderMap, std::move(Reflection), *Map, std::move(Bound),
			ResourceIndex, PermutationId, FactoryType, Parameters});
		if (!Shader) return std::unexpected("Incomplete shader bindings or invalid construction parameters");
		return Shader;
	}

	auto FShaderType::ShouldCompilePermutation(const FShaderPermutationParameters& Parameters) const -> bool
	{
		return ShouldCompilePermutationFn ? ShouldCompilePermutationFn(Parameters) : true;
	}

	auto FShaderType::ApplyParameterCompilationEnvironment(FShaderCompileOptions& CompileOptions) const -> void
	{
		const auto SetMacro = [&](std::string MacroName, std::string Value) {
			const auto Existing = std::ranges::find(CompileOptions.Macros, MacroName, &FShaderMacroDefinition::Name);
			if (Existing == CompileOptions.Macros.end()) CompileOptions.Macros.emplace_back(std::move(MacroName), std::move(Value));
			else Existing->Value = std::move(Value);
		};
		if (Frequency == EShaderFrequency::Vertex || Frequency == EShaderFrequency::Fragment)
			SetMacro("DURIN_STAGE_PARAMETER_SPACES", "1");
		if (ParametersMetadata)
		{
			// Invalid metadata is rejected at binding admission; its distinct key must
			// never select a previously accepted valid schema.
			const auto MacroName = std::format("DURIN_PARAMETER_SCHEMA_{}", FXxHash128::HashBuffer(Name).ToString());
			SetMacro(MacroName, ParameterSchema ? std::format("\"{}\"", ParameterSchema->Identity.ToString()) : "invalid");
		}
	}

	auto FShaderType::ModifyCompilationEnvironment(const FShaderPermutationParameters& Parameters, FShaderCompileOptions& CompileOptions) const -> void
	{
		if (ModifyCompilationEnvironmentFn)
		{
			ModifyCompilationEnvironmentFn(Parameters, CompileOptions);
		}
		ApplyParameterCompilationEnvironment(CompileOptions);
	}

	auto FShaderType::GetTypeList() -> const std::vector<const FShaderType*>&
	{
		return GetShaderTypeRegistry().GetTypeList();
	}

	FShader::FShader(CompiledShaderInitializerType&& Initializer, std::span<const FShaderParameterBinding> ElementBindings)
		: Type(Initializer.Type)
		, ShaderMap(Initializer.ShaderMap)
		, Bindings(std::move(Initializer.Bindings))
		, Reflection(std::move(Initializer.Reflection))
		, BindingLayout(Reflection, Bindings.GetResources(), ElementBindings)
		, ResourceIndex(Initializer.ResourceIndex)
	{
	}

	auto FShader::GetOrCreateRHIShader(bool bRequired) -> FRHIShader*
	{
		return ShaderMap && ResourceIndex != INDEX_NONE_U32
			? ShaderMap->GetResource()->GetShader(ResourceIndex, bRequired) : nullptr;
	}
}
