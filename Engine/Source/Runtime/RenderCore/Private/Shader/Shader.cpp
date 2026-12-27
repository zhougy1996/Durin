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
			auto Schema = Category == EShaderTypeCategory::Material || Category == EShaderTypeCategory::MeshMaterial
				? BuildShaderParameterSchema(*ParametersMetadata)
				: Private::BuildRegisteredShaderParameterSchema(*ParametersMetadata, ParameterHostBindings);
			if (Schema) ParameterSchema = std::make_unique<const FShaderParameterSchema>(std::move(*Schema));
			else ParameterSchemaError = Schema.error();
		}
		GetShaderTypeRegistry().Register(this);
	}

	auto FShaderType::GetParameterSchema() const -> std::expected<const FShaderParameterSchema*, std::string>
	{
		if (!ParameterSchemaError.empty()) return std::unexpected(ParameterSchemaError);
		return ParameterSchema.get();
	}

	auto FShaderType::BindParameters(const FShaderCompilerOutput& Output) const
		-> std::expected<FShaderBindingContent, std::string>
	{
		const auto& Code = Output.GetShaderCode();
		if (Code->Frequency != Frequency || (!EntryPoint.empty() && Code->SourceEntryPoint != EntryPoint))
			return std::unexpected("Wrong compiled stage for " + Name);
		return BindParameters(Output.GetParameterMap(), Code->Reflection);
	}

	auto FShaderType::BindParameters(const FShaderParameterMap& Map, const FShaderReflectionData& Facts) const
		-> std::expected<FShaderBindingContent, std::string>
	{
		if (!ParameterSchema || ParameterHostBindings.size() != ParameterSchema->Fields.size())
			return std::unexpected("Registered resource layout required for " + Name);
		FShaderBindingContent Content{ParameterSchema->Identity};
		for (const auto& Host : ParameterHostBindings)
		{
			const auto& Field = ParameterSchema->Fields[Host.MemberIndex];
			const auto* Allocation = Map.FindParameterAllocation(Host.Name);
			if (!Allocation) continue;
			if (Allocation->Type != Field.Type || Allocation->Size != Field.ArraySize)
				return std::unexpected("Incompatible shader parameter " + Field.QualifiedName);
			if (Field.ResourceShape != EShaderResourceShape::Unknown || Field.ConstantBufferSize)
			{
				const auto Fact = std::ranges::find(Facts.ResourceBindings, Host.Name, &FShaderResourceBinding::Name);
				if (Fact == Facts.ResourceBindings.end()
					|| (Field.ResourceShape != EShaderResourceShape::Unknown && Fact->ResourceShape != Field.ResourceShape)
					|| (Field.ConstantBufferSize && (Fact->ConstantBufferSize != Field.ConstantBufferSize
						|| Fact->ConstantMembers != Field.ConstantMembers)))
					return std::unexpected("Incompatible shader resource layout " + Field.QualifiedName);
			}
			Content.Members.push_back({Host.MemberIndex, Host.Type, Allocation->SetIndex,
				Allocation->BaseIndex, Allocation->Size});
		}
		if (Content.Members.size() != Map.GetParameterAllocations().size())
			return std::unexpected("Undeclared shader parameter for " + Name);
		std::ranges::sort(Content.Members, {}, &FShaderBindingContent::FMember::MemberIndex);
		return Content;
	}

	auto FShaderType::ResolveParameters(const FShaderBindingContent& Content) const
		-> std::expected<FShaderParameterBindings, std::string>
	{
		if (!ParameterSchema || ParameterSchema->Identity != Content.SchemaIdentity
			|| ParameterHostBindings.size() != ParameterSchema->Fields.size())
			return std::unexpected("Incompatible shader parameter layout for " + Name);
		std::vector<const FShaderBindingContent::FMember*> ByMember(ParameterHostBindings.size());
		std::set<std::pair<uint32, uint32>> Locations;
		for (const auto& Member : Content.Members)
		{
			if (Member.SetIndex > 65535 || Member.BindingIndex > 65535
				|| Member.MemberIndex >= ByMember.size() || ByMember[Member.MemberIndex]
				|| !Locations.emplace(Member.SetIndex, Member.BindingIndex).second)
				return std::unexpected("Invalid or duplicate shader binding for " + Name);
			ByMember[Member.MemberIndex] = &Member;
		}

		// RDG pruning walks target offsets, independent of Cook layout and compiler order.
		FShaderParameterBindings Bound;
		for (const auto& Host : ParameterHostBindings)
		{
			const auto& Field = ParameterSchema->Fields[Host.MemberIndex];
			const auto* Member = ByMember[Host.MemberIndex];
			if (!Member && Field.bOptional) continue;
			if (!Member || Member->Type != Host.Type || Member->ArraySize != Field.ArraySize)
				return std::unexpected("Missing or incompatible shader binding " + Field.QualifiedName);
			Bound.Add({Host.Offset, Member->SetIndex, Member->BindingIndex, Host.Type, Member->ArraySize});
		}
		return Bound;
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
		uint32 ResourceIndex, uint32 PermutationId, const FVertexFactoryType* FactoryType, const FShaderCompilerOutput* Output) const
		-> std::expected<std::unique_ptr<FShader>, std::string>
	{
		const bool Material = Category == EShaderTypeCategory::Material || Category == EShaderTypeCategory::MeshMaterial;
		if (bool(FactoryType) != (Category == EShaderTypeCategory::MeshMaterial))
			return std::unexpected("Shader construction data does not match the registered category");
		FShaderParameterBindings Bound;
		if (!Material)
		{
			if (!ParameterSchemaError.empty()) return std::unexpected(ParameterSchemaError);
			if (ParameterSchema)
			{
				const auto& Facts = ShaderMap.GetResource()->GetStage(ResourceIndex)->Reflection;
				// Code-only content still carries its named interface until the library cutover.
				auto Content = Output ? BindParameters(Output->GetParameterMap(), Facts)
					: FShaderParameterMap::FromReflection(Facts).and_then([&](const auto& Map) {
						return BindParameters(Map, Facts);
					});
				if (!Content) return std::unexpected(Content.error());
				auto Resolved = ResolveParameters(*Content);
				if (!Resolved) return std::unexpected(Resolved.error());
				Bound = std::move(*Resolved);
			}
		}
		auto Shader = Factory({this, ShaderMap, std::move(Bound), ResourceIndex, PermutationId, FactoryType});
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
