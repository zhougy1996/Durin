#include "Materials/MaterialBindingSchema.h"
#include "ShaderCore.h"
#include "MaterialTranslatedProgram.h"
#include "Materials/MaterialProgramCompiler.h"
#include "Shader/MaterialShader.h"

namespace Durin
{
    static auto BuildMaterialBaseParameterSchema(const FMaterialRenderLayout& Layout,
        std::span<const FMaterialParameterCollectionLayout> Collections) -> FShaderParameterSchema
    {
        FShaderParameterSchema Schema;
        Schema.Fields.reserve(1 + Layout.Resources.size() * 2 + Collections.size());
        auto Add = [&](std::string Name, std::string Path, std::string Type, ERHIBindingType Kind,
            uint32 Index = 0, EShaderResourceShape Shape = EShaderResourceShape::Unknown) -> FShaderParameterField& {
            return Schema.Fields.emplace_back(FShaderParameterField{
                .QualifiedName = std::move(Path), .ShaderName = std::move(Name), .Type = Kind,
                .bOptional = true, .ShaderType = std::move(Type), .OwnerName = "Material",
                .ProviderIndex = Index, .ResourceShape = Shape});
        };

        auto& Material = Add("Material", "Material.Uniform", "ConstantBuffer<MaterialUniform>", ERHIBindingType::UniformBuffer);
        Material.ConstantBufferSize = Layout.UniformPayloadSize;
        if (Layout.UniformPayloadSize)
        {
            Material.ConstantMembers.push_back({"Reserved", 0, MaterialUniformHeaderBytes});
            for (uint32 I = 0; I < Layout.OutputSlotCount(); ++I)
                Material.ConstantMembers.push_back({GetMaterialOutputName(I), MaterialUniformHeaderBytes + 16 * I, 16});
        }
        for (uint32 Index = 0; Index < Layout.Resources.size(); ++Index)
        {
            const bool Cube = Layout.Resources[Index] == EMaterialTextureDimension::TextureCube;
            Add(GetMaterialTextureParameterName(Index), "Material.Texture." + std::to_string(Index),
                Cube ? "TextureCube<float4>" : "Texture2D<float4>", ERHIBindingType::Texture, Index,
                Cube ? EShaderResourceShape::TextureCube : EShaderResourceShape::Texture2D);
            Add(GetMaterialSamplerParameterName(Index), "Material.Sampler." + std::to_string(Index),
                "SamplerState", ERHIBindingType::Sampler, Index);
        }
        for (uint32 Index = 0; Index < Collections.size(); ++Index)
        {
            const auto& Collection = Collections[Index];
            auto& Field = Add(GetMaterialCollectionParameterName(Index), "Material.Collection." + Collection.CollectionId.ToString(),
                std::format("ConstantBuffer<MaterialCollectionUniform{}>", Index), ERHIBindingType::UniformBuffer, Index);
            Field.ConstantBufferSize = Collection.UniformLayout.UniformPayloadSize;
            Field.ConstantMembers.push_back({"Reserved", 0, 16});
            for (uint32 I = 0; I < Collection.UniformLayout.Fields.size(); ++I)
                Field.ConstantMembers.push_back({std::format("Value{}", I), 16 + 16 * I, 16});
        }
        return Schema;
    }

    auto FMaterialParameterSchemas::FindOrBuild(const std::string& TypeName, const FMaterialRenderLayout& Layout, std::span<const FMaterialParameterCollectionLayout> Collections)
        -> std::expected<const FShaderParameterSchema*, std::string>
    {
        if (const auto It = ByType.find(TypeName); It != ByType.end()) return &It->second;
        if (Base.Fields.empty())
            Base = BuildMaterialBaseParameterSchema(Layout, Collections);
        auto Schema = Base;
        const auto& Types = FShaderType::GetTypeList();
        const auto Type = std::ranges::find_if(Types, [&](const auto* T) { return T->GetName() == TypeName; });
        if (Type == Types.end()) return std::unexpected("Registered parameter owner is missing");
        const auto* Description = FindMaterialShaderEntry(TypeName);
        const auto ShaderSchema = (*Type)->GetParameterSchema();
        if (!ShaderSchema) return std::unexpected(ShaderSchema.error());
        const auto FactorySchema = Description && Description->VertexFactory
            ? Description->VertexFactory->GetShaderParameterSchema(Description->Frequency) : nullptr;
        if (!FactorySchema) return std::unexpected(FactorySchema.error());
        for (const auto* Owned : {*ShaderSchema, *FactorySchema})
        {
            if (!Owned) continue;
            for (auto Field : Owned->Fields)
            {
                if (Field.OwnerName.empty() || Field.ShaderType.empty())
                    return std::unexpected("Material shader parameters require owning scope and shader type metadata");
                if (Owned == *ShaderSchema && Field.OwnerName == "VertexFactory")
                    return std::unexpected("Only vertex factory declarations can supply factory draw fields");
                Field.QualifiedName = Field.OwnerName + "." + Field.QualifiedName;
                const auto Existing = std::ranges::find(Schema.Fields, Field.ShaderName, &FShaderParameterField::ShaderName);
                if (Existing != Schema.Fields.end())
                {
                    if (Existing->Type != Field.Type || Existing->Kind != Field.Kind || Existing->ArraySize != Field.ArraySize
                        || Existing->OwnerName != Field.OwnerName || Existing->ResourceShape != Field.ResourceShape
                        || Existing->ShaderType != Field.ShaderType)
                        return std::unexpected("Composed shader parameter declarations conflict");
                    Existing->bOptional = Field.bOptional; Existing->Scope = Field.Scope;
                }
                else Schema.Fields.push_back(std::move(Field));
            }
        }
        if (Description && Description->ResolveStaticUniform)
            for (auto& Field : Schema.Fields)
                if (!Description->ResolveStaticUniform(Field))
                    return std::unexpected("Invalid static uniform member: " + Field.QualifiedName);
        auto Canonical = CanonicalizeShaderParameterSchema(std::move(Schema));
        if (!Canonical) return std::unexpected(Canonical.error());
        return &ByType.emplace(TypeName, std::move(*Canonical)).first->second;
    }

    auto ValidateMaterialShaderBindings(const FShaderReflectionData& Reflection, const FShaderParameterSchema& Schema,
        EShaderFrequency Frequency)
        -> std::expected<std::vector<FMaterialShaderBinding>, std::string>
    {
        const auto Stage = Frequency == EShaderFrequency::Vertex ? EShaderStageFlags::Vertex : EShaderStageFlags::Fragment;
        if ((Frequency != EShaderFrequency::Vertex && Frequency != EShaderFrequency::Fragment)
            || std::ranges::any_of(Reflection.ResourceBindings, [&](const auto& B) { return B.StageFlags != Stage; }))
            return std::unexpected("Material parameter stage is incompatible");
        if (Reflection.ResourceBindings.size() > 256)
            return std::unexpected("Unsupported material parameter layout");
        std::vector<FMaterialShaderBinding> Result;
        std::set<std::pair<uint32, uint32>> Seen;
        std::set<std::string> Names;
        for (auto& Binding : Reflection.ResourceBindings)
        {
            const auto Field = std::ranges::find(Schema.Fields, Binding.Name, &FShaderParameterField::ShaderName);
            if (Field == Schema.Fields.end() || Binding.Type != Field->Type || Binding.ArraySize != Field->ArraySize
                || (Field->ResourceShape != EShaderResourceShape::Unknown && Binding.ResourceShape != Field->ResourceShape)
                || (Field->ConstantBufferSize && (Binding.ConstantBufferSize != Field->ConstantBufferSize || Binding.ConstantMembers != Field->ConstantMembers))
                || !Seen.emplace(Binding.SetIndex, Binding.BindingIndex).second || !Names.insert(Binding.Name).second)
                return std::unexpected("Compiled parameter name, kind, array or allocation is incompatible with its schema");
            if (Binding.StaticUniform != Field->StaticUniform)
                return std::unexpected("Compiled static uniform does not match its schema: " + Binding.Name);
            Result.push_back({Binding.Name, Field->QualifiedName, Field->OwnerName, Field->ProviderIndex, Binding.SetIndex,
                Binding.BindingIndex, Binding.Type, Binding.ArraySize, Field->Scope,
                Binding.ResourceShape, Binding.ConstantBufferSize});
        }
        for (const auto& Field : Schema.Fields)
            if (!Field.bOptional && !Names.contains(Field.ShaderName)) return std::unexpected("Required shader parameter was optimized out or omitted");
        std::ranges::sort(Result, {}, &FMaterialShaderBinding::QualifiedName);
        return Result;
    }

    auto GetMaterialParameterMapIdentity(const FMaterialShaderEntryRequest& Entry, const FShaderCode& Code) -> FXxHash128
    {
        FXxHash128Builder Hash;
        const auto Product = Entry.Mesh ? GetMaterialShaderIdentityHash(FMeshMaterialShaderPermutationIdentity{
            Entry.Shader, Entry.Mesh->VertexFactoryType, Entry.Mesh->MeshPassKey, Entry.Mesh->MeshPermutationId}) : GetMaterialShaderIdentityHash(Entry.Shader);
        Hash.UpdateValue(Product.HashLow); Hash.UpdateValue(Product.HashHigh);
        Hash.UpdateValue(Entry.ParameterSchemaIdentity.HashLow); Hash.UpdateValue(Entry.ParameterSchemaIdentity.HashHigh);
        Hash.UpdateValue(Code.GetCodeHash().HashLow); Hash.UpdateValue(Code.GetCodeHash().HashHigh);
        Hash.UpdateValue(Code.GetTarget().SettingsDigest.HashLow); Hash.UpdateValue(Code.GetTarget().SettingsDigest.HashHigh);
        auto Text = [&](std::string_view Value) { Hash.UpdateValue(static_cast<uint32>(Value.size())); Hash.Update(Value); };
        for (const auto& B : Entry.Bindings) {
            Text(B.Name); Text(B.QualifiedName); Text(B.OwnerName);
            Hash.UpdateValue(B.ResourceIndex); Hash.UpdateValue(B.SetIndex); Hash.UpdateValue(B.BindingIndex);
            Hash.UpdateValue(static_cast<uint8>(B.Type));
            Hash.UpdateValue(B.ArraySize); Hash.UpdateValue(static_cast<uint8>(B.Scope));
            Hash.UpdateValue(static_cast<uint8>(B.ResourceShape)); Hash.UpdateValue(B.ConstantBufferSize);
            const auto Reflected = std::ranges::find(Code->Reflection.ResourceBindings, B.Name, &FShaderResourceBinding::Name);
            if (Reflected != Code->Reflection.ResourceBindings.end()) {
                Hash.UpdateValue(static_cast<uint32>(Reflected->ConstantMembers.size()));
                for (const auto& M : Reflected->ConstantMembers) { Text(M.Name); Hash.UpdateValue(M.Offset); Hash.UpdateValue(M.Size); }
            }
        }
        return Hash.Finalize();
    }

}
