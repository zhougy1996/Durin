#include "Shader/GlobalShader.h"

namespace Durin
{
	namespace
	{
		class FGlobalShaderTypeRegistry
		{
		public:
			auto Register(const FGlobalShaderType* Type) -> void
			{
				check(Type);
				const auto It = std::ranges::find_if(Types, [Type](const auto* Existing) {
					return Existing->GetFName() == Type->GetFName();
				});
				checkf(It == Types.end(), "Duplicate global shader implementation: {}", Type->GetName());
				Types.push_back(Type);
			}

			auto GetTypes() const -> const std::vector<const FGlobalShaderType*>&
			{
				return Types;
			}

		private:
			std::vector<const FGlobalShaderType*> Types;
		};

		auto GetGlobalShaderTypeRegistry() -> FGlobalShaderTypeRegistry&
		{
			static FGlobalShaderTypeRegistry Registry;
			return Registry;
		}

	} // namespace

	FGlobalShaderSetRegistration::FGlobalShaderSetRegistration(
		std::string_view Owner,
		std::string_view Name,
		EShaderRequestEligibility Eligibility,
		std::initializer_list<const FGlobalShaderType*> Types)
	{
		FShaderRuntimeRequest Request;
		Request.Category = EShaderRuntimeRequestCategory::GlobalSet;
		Request.Owner = Owner;
		Request.Name = Name;
		std::vector<const FShaderType*> BaseTypes(Types.begin(), Types.end());
		FShaderOperationResult Error;
		Error = RegisterShaderRuntimeRequest(
			std::move(Request), Eligibility, Registration, BaseTypes);
		requiref(Registration.IsValid(),
			"Global Shader set registration failed for '{}': {}", Name, std::string(Error.error()));
	}

	FGlobalShaderType::FGlobalShaderType(
		std::string_view InName,
		std::string_view InVirtualShaderPath,
		EShaderFrequency InFrequency,
		std::string_view InEntryPoint,
		FShaderFactoryFunction InFactory,
		FShaderTypeCallbacks InTypeCallbacks,
		const FShaderParametersMetadata* InParametersMetadata)
		: FShaderType(
			InName, InVirtualShaderPath, InFrequency, InEntryPoint, {}, InFactory,
			InTypeCallbacks,
			InParametersMetadata, EShaderTypeCategory::Global)
	{
		GetGlobalShaderTypeRegistry().Register(this);
	}

	auto FGlobalShaderType::GetTypeList()
		-> const std::vector<const FGlobalShaderType*>&
	{
		return GetGlobalShaderTypeRegistry().GetTypes();
	}

	auto FGlobalShaderMap::BeginUpdate_RenderThread() -> uint64
	{
		const auto Revision = (PublicationRevision.load() + 1) | uint64(1);
		PublicationRevision.store(Revision);
		return Revision;
	}

	void FGlobalShaderMap::EndUpdate_RenderThread(uint64 Revision, std::optional<FSections> Sections)
	{
		if (PublicationRevision.load() != Revision) return;
		if (Sections) PublishedShaders.swap(*Sections);
		++PublicationRevision;
	}

	auto FGlobalShaderMap::FindSection(const FGlobalShaderType& Type) const -> std::shared_ptr<FShaderMapBase>
	{
		const auto Found = PublishedShaders.find(&Type);
		return Found != PublishedShaders.end() ? Found->second : nullptr;
	}

	auto FGlobalShaderMap::Shutdown_RenderThread() -> void
	{
		PublishedShaders.clear();
		PublicationRevision.store((PublicationRevision.load() | uint64(1)) + 1);
	}

	auto GetGlobalShaderMap() -> FGlobalShaderMap&
	{
		static FGlobalShaderMap Map;
		return Map;
	}

} // namespace Durin
