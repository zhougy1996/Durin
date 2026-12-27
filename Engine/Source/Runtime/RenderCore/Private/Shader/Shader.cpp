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
		const FShaderParametersMetadata* InParametersMetadata, EShaderTypeCategory InCategory,
		FResolveShaderStaticUniform ResolveStaticUniform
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
#if DURIN_WITH_EDITOR
		, ModifyCompilationEnvironmentFn(InModifyCompilationEnvironment)
#endif
	{
		if (ParametersMetadata)
		{
			auto Layout = Private::RegisterShaderParameters(*ParametersMetadata, ResolveStaticUniform);
			if (Layout) ParameterLayout = std::make_unique<const FRegisteredShaderParameters>(std::move(*Layout));
			else ParameterLayoutError = Layout.error();
		}
		GetShaderTypeRegistry().Register(this);
	}

	auto FShaderType::GetParameterLayout() const -> std::expected<const FRegisteredShaderParameters*, std::string>
	{
		if (!ParameterLayoutError.empty()) return std::unexpected(ParameterLayoutError);
		return ParameterLayout.get();
	}

	auto FShaderType::BindParameters(const FShaderCompilerOutput& Output) const
		-> std::expected<FShaderBindingContent, std::string>
	{
		const auto& Code = Output.GetShaderCode();
		if (Code->Frequency != Frequency || (!EntryPoint.empty() && Code->SourceEntryPoint != EntryPoint))
			return std::unexpected("Wrong compiled stage for " + Name);
		if (!ParameterLayoutError.empty()) return std::unexpected(ParameterLayoutError);
		if (!ParameterLayout) return FShaderBindingContent{};
		if (ParameterLayout->Traversal.size() != ParameterLayout->Fields.size())
			return std::unexpected("Registered resource layout required for " + Name);
		auto Matches = Output.BindParameters({ParameterLayout->Fields});
		if (!Matches) return std::unexpected(Matches.error());
		FShaderBindingContent Content{ParameterLayout->Identity};
		std::vector<EShaderParameterType> Types(ParameterLayout->Fields.size());
		for (const auto& Host : ParameterLayout->Traversal) Types[Host.MemberIndex] = Host.Type;
		for (const auto& Match : *Matches)
		{
			const auto& A = Match.Allocation;
			Content.Members.push_back({Match.MemberIndex, Types[Match.MemberIndex], A.SetIndex, A.BaseIndex, A.Size});
		}
		return Content;
	}

	auto FShaderType::ResolveParameters(const FShaderBindingContent& Content) const
		-> std::expected<FShaderParameterBindings, std::string>
	{
		if (!ParameterLayoutError.empty()) return std::unexpected(ParameterLayoutError);
		if (!ParameterLayout)
		{
			if (!Content.SchemaIdentity.IsZero() || !Content.Members.empty())
				return std::unexpected("Unexpected bindings for " + Name);
			return FShaderParameterBindings{};
		}
		return FShaderParameterBindings::Resolve(*ParameterLayout, Content);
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

	auto FShaderType::CreateShaderInstance(FShaderMapBase& ShaderMap,
		uint32 ResourceIndex, uint32 PermutationId, const FVertexFactoryType* FactoryType, FShaderParameterBindings Bound) const
		-> std::expected<std::unique_ptr<FShader>, std::string>
	{
		if (bool(FactoryType) != (Category == EShaderTypeCategory::MeshMaterial))
			return std::unexpected("Shader construction data does not match the registered category");
		auto Shader = Factory({this, ShaderMap, std::move(Bound), ResourceIndex, PermutationId, FactoryType});
		if (!Shader) return std::unexpected("Incomplete shader bindings or invalid construction parameters");
		return Shader;
	}

	auto FShaderType::ShouldCompilePermutation(const FShaderPermutationParameters& Parameters) const -> bool
	{
		return ShouldCompilePermutationFn ? ShouldCompilePermutationFn(Parameters) : true;
	}

#if DURIN_WITH_EDITOR
	auto FShaderType::ApplyParameterCompilationEnvironment(FShaderCompileOptions& CompileOptions) const -> void
	{
		if (Frequency == EShaderFrequency::Vertex || Frequency == EShaderFrequency::Fragment)
		{
			constexpr std::string_view Name = "DURIN_STAGE_PARAMETER_SPACES";
			const auto Existing = std::ranges::find(CompileOptions.Macros, Name, &FShaderMacroDefinition::Name);
			if (Existing == CompileOptions.Macros.end()) CompileOptions.Macros.emplace_back(Name, "1");
			else Existing->Value = "1";
		}
		if (!ParametersMetadata) return;
		// A present zero signature is invalid and cannot reach a flight or cache.
		CompileOptions.ParameterSignatures[{EntryPoint, Frequency}] = ParameterLayout ? ParameterLayout->Identity : FXxHash128{};
		if (ParameterLayout)
			for (const auto& Field : ParameterLayout->Fields)
				if (Field.StaticUniform.Slot != ERHIUniformBufferStaticSlot::Count)
					CompileOptions.StaticUniforms.insert_or_assign(Field.ShaderName, Field.StaticUniform);
	}

	auto FShaderType::ModifyCompilationEnvironment(const FShaderPermutationParameters& Parameters, FShaderCompileOptions& CompileOptions) const -> void
	{
		if (ModifyCompilationEnvironmentFn)
		{
			ModifyCompilationEnvironmentFn(Parameters, CompileOptions);
		}
		ApplyParameterCompilationEnvironment(CompileOptions);
	}
#endif

	auto FShaderType::GetTypeList() -> const std::vector<const FShaderType*>&
	{
		return GetShaderTypeRegistry().GetTypeList();
	}

	FShader::FShader(CompiledShaderInitializerType&& Initializer)
		: Type(Initializer.Type)
		, ShaderMap(&Initializer.ShaderMap)
		, Bindings(std::move(Initializer.Bindings))
		, ResourceIndex(Initializer.ResourceIndex)
	{
	}

	auto FShader::GetOrCreateRHIShader(bool bRequired) -> FRHIShader*
	{
		return ShaderMap->GetResource()->GetShader(ResourceIndex, bRequired);
	}
}
