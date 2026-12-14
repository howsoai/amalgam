//project headers:
#include "AssetManager.h"

#include "Amalgam.h"
#include "BinaryPacking.h"
#include "EntityExternalInterface.h"
#include "EvaluableNode.h"
#include "FileSupportCSV.h"
#include "FileSupportJSON.h"
#include "FileSupportYAML.h"
#include "Interpreter.h"
#include "Parser.h"
#include "PlatformSpecific.h"

//system headers:
#include <ctime>
#include <fstream>
#include <iostream>
#include <regex>
#include <sstream>

AssetManager asset_manager;

AssetManager::AssetParameters::AssetParameters(std::string resource_path, std::string file_type,
	bool is_entity, std::string_view relative_to_file)
{

	if(relative_to_file.empty())
	{
		resourcePath = std::move(resource_path);
	}
	else
	{
		std::filesystem::path res_path = std::move(resource_path);
		if(!res_path.is_absolute())
		{
			std::filesystem::path relative_to_file_path = relative_to_file;
			if(!relative_to_file_path.empty() && relative_to_file_path.has_filename())
				relative_to_file_path = relative_to_file_path.parent_path();

			//combine the relative_to_file_path directory with the relative resource path
			res_path = relative_to_file_path / res_path;
		}

		resourcePath = res_path.generic_string();
	}

	resourceType = std::move(file_type);
	topEntity = nullptr;

	if(resourceType == "")
	{
		std::string path, file_base;
		Platform_SeparatePathFileExtension(resourcePath, path, file_base, resourceType);
	}

	if(resourceType == FILE_EXTENSION_AMLG_METADATA || resourceType == FILE_EXTENSION_AMALGAM)
	{
		includeRandSeeds = false;
		escapeResourceName = false;
		escapeContainedResourceNames = true;
		transactional = false;
		prettyPrint = true;
		sortKeys = false;
		flatten = false;
		parallelCreate = false;
		executeOnLoad = false;
		loadExternalFiles = true;
		requireVersionCompatibility = true;
		toMemory = false;
	}
	else if(resourceType == FILE_EXTENSION_JSON || resourceType == FILE_EXTENSION_YAML
		|| resourceType == FILE_EXTENSION_CSV)
	{
		includeRandSeeds = false;
		escapeResourceName = false;
		escapeContainedResourceNames = false;
		transactional = false;
		prettyPrint = false;
		sortKeys = false;
		flatten = false;
		parallelCreate = false;
		executeOnLoad = false;
		loadExternalFiles = false;
		requireVersionCompatibility = false;
		toMemory = false;
	}
	else if(resourceType == FILE_EXTENSION_COMPRESSED_AMALGAM_CODE)
	{
		includeRandSeeds = is_entity;
		escapeResourceName = false;
		escapeContainedResourceNames = false;
		transactional = is_entity;
		prettyPrint = false;
		sortKeys = false;
		flatten = is_entity;
		parallelCreate = false;
		executeOnLoad = is_entity;
		loadExternalFiles = false;
		requireVersionCompatibility = true;
		toMemory = false;
	}
	else
	{
		includeRandSeeds = is_entity;
		escapeResourceName = false;
		escapeContainedResourceNames = false;
		transactional = false;
		prettyPrint = false;
		sortKeys = false;
		flatten = is_entity;
		parallelCreate = false;
		executeOnLoad = is_entity;
		loadExternalFiles = false;
		requireVersionCompatibility = false;
		toMemory = false;
	}

	UpdateResources();
}

void AssetManager::AssetParameters::SetParams(EvaluableNode::AssocRef params)
{
	EvaluableNode::GetValueFromMappedChildNodesReference(params, ENBISI_include_rand_seeds, includeRandSeeds);
	EvaluableNode::GetValueFromMappedChildNodesReference(params, ENBISI_escape_resource_name, escapeResourceName);
	EvaluableNode::GetValueFromMappedChildNodesReference(params, ENBISI_escape_contained_resource_names, escapeContainedResourceNames);
	EvaluableNode::GetValueFromMappedChildNodesReference(params, ENBISI_transactional, transactional);
	EvaluableNode::GetValueFromMappedChildNodesReference(params, ENBISI_pretty_print, prettyPrint);
	EvaluableNode::GetValueFromMappedChildNodesReference(params, ENBISI_sort_keys, sortKeys);
	EvaluableNode::GetValueFromMappedChildNodesReference(params, ENBISI_flatten, flatten);
	EvaluableNode::GetValueFromMappedChildNodesReference(params, ENBISI_parallel_create, parallelCreate);
	EvaluableNode::GetValueFromMappedChildNodesReference(params, ENBISI_execute_on_load, executeOnLoad);
	EvaluableNode::GetValueFromMappedChildNodesReference(params, ENBISI_load_external_files, loadExternalFiles);
	EvaluableNode::GetValueFromMappedChildNodesReference(params, ENBISI_require_version_compatibility, requireVersionCompatibility);
}

void AssetManager::AssetParameters::UpdateResources()
{
	//get file path based on the file being stored
	std::string path, file_base;
	Platform_SeparatePathFileExtension(resourcePath, path, file_base, extension);

	//escape the string if necessary, otherwise just use the regular one
	if(escapeResourceName)
	{
		resourceBasePath = path + FilenameEscapeProcessor::SafeEscapeFilename(file_base);
		resourcePath = resourceBasePath + "." + extension;
	}
	else //resourcePath stays the same
	{
		resourceBasePath = path + file_base;
	}
}

//returns a pair of success followed by version number if a version can be found in an Amalgam metadata file
static std::pair<bool, std::string> FindVersionStringInAmlgMetadata(std::ifstream &file)
{
	//read 200 bytes and null terminate
	std::array<char, 201> buffer;
	file.read(buffer.data(), 200);
	buffer[file.gcount()] = '\0';
	std::string str(buffer.data());

	//match on semantic version
	std::regex pattern("version (\\d+\\.\\d+\\.\\d+(?:-\\w+\\.\\d+)?(?:-\\w+)?(?:\\+\\w+)?(?:\\.\\w+)?)");

	std::smatch match;
	if(std::regex_search(str, match, pattern))
		return {true, match[1].str()};
	else
		return {false, ""};
}

//returns a pair of success followed by version number if a version can be found in an Amalgam execute on load file
std::pair<bool, std::string> FindVersionStringInAmlgExecOnLoad(std::ifstream &file)
{
	//read 200 bytes and null terminate
	std::array<char, 201> buffer;
	file.read(buffer.data(), 200);
	buffer[file.gcount()] = '\0';
	std::string str(buffer.data());

	//match on semantic version
	std::regex pattern("\"amlg_version\" \"(\\d+\\.\\d+\\.\\d+(?:-\\w+\\.\\d+)?(?:-\\w+)?(?:\\+\\w+)?(?:\\.\\w+)?)\"");

	std::smatch match;
	if(std::regex_search(str, match, pattern))
		return {true, match[1].str()};
	else
		return {false, ""};
}

std::tuple<std::string, std::string, bool> AssetManager::GetFileStatus(std::string &resource_path)
{
	std::string path, file_base, extension;
	Platform_SeparatePathFileExtension(resource_path, path, file_base, extension);

	if(extension == FILE_EXTENSION_COMPRESSED_AMALGAM_CODE)
	{
		std::ifstream f(resource_path, std::fstream::binary | std::fstream::in);

		if(!f.good())
			return std::make_tuple("Cannot open file", "", false);

		size_t header_size = 0;
		auto [error_message, version, success] = FileSupportCAML::ReadHeader(f, header_size);
		if(!success)
			return std::make_tuple(error_message, version, false);

		return std::make_tuple("", version, true);
	}
	else if(extension == FILE_EXTENSION_AMALGAM)
	{
		//make sure path can be opened
		std::ifstream file(resource_path, std::fstream::binary | std::fstream::in);
		if(!file.good())
			return std::make_tuple("Cannot open file", "", false);

		//check metadata file
		std::string metadata_path = path + file_base + FILE_EXTENSION_AMLG_METADATA;
		std::ifstream metadata_file(path, std::fstream::binary | std::fstream::in);
		if(metadata_file.good())
		{
			auto [version_found, version] = FindVersionStringInAmlgMetadata(metadata_file);
			if(version_found)
			{
				auto [error_message, success] = AssetManager::ValidateVersionAgainstAmalgam(version);
				if(success)
					return std::make_tuple(error_message, version, true);
			}
		}

		//try to find the version in the amalgam file itself
		auto [version_found, version] = FindVersionStringInAmlgExecOnLoad(file);
		if(version_found)
		{
			auto [error_message, success] = AssetManager::ValidateVersionAgainstAmalgam(version);
			if(success)
				return std::make_tuple(error_message, version, true);
		}

		//was able to open, but no version
		return std::make_tuple("", "", true);
	}
	else
	{
		std::ifstream f(resource_path, std::fstream::binary | std::fstream::in);
		if(!f.good())
			return std::make_tuple("Cannot open file", "", false);

		return std::make_tuple("", "", true);
	}
}

EvaluableNodeReference AssetManager::LoadResource(AssetParameters *asset_params, EvaluableNodeManager *enm,
	EntityExternalInterface::LoadEntityStatus &status, EvaluableNodeParsing::Parser *parent_parser)
{
	//load this entity based on file_type
	if(asset_params->resourceType == FILE_EXTENSION_AMALGAM || asset_params->resourceType == FILE_EXTENSION_AMLG_METADATA)
	{
		std::string code;
		if(asset_params->toMemory)
			code = asset_params->resourceContents;
		else
		{
			bool code_success;
			std::tie(code, code_success) = Platform_OpenFileAsString(asset_params->resourcePath);
			if(!code_success)
			{
				status.SetStatus(false, code);
				if(asset_params->resourceType == FILE_EXTENSION_AMALGAM)
					std::cerr << code << std::endl;
				return EvaluableNodeReference::Null();
			}
		}

		StringManipulation::RemoveBOMFromUTF8String(code);

		auto [node, warnings, char_with_error, code_complete]
			= EvaluableNodeParsing::Parse(code, enm, asset_params->transactional,
				&asset_params->resourcePath, debugSources, asset_params->loadExternalFiles, parent_parser);
		for(auto &w : warnings)
			std::cerr << w << std::endl;
		return node;
	}
	else if(asset_params->resourceType == FILE_EXTENSION_JSON)
	{
		if(asset_params->toMemory)
		{
			status.SetStatus(false, "Cannot load " + asset_params->resourceType + " from memory");
			return EvaluableNodeReference::Null();
		}
		return EvaluableNodeReference(EvaluableNodeJSONTranslation::Load(asset_params->resourcePath, enm, status), true);
	}
	else if(asset_params->resourceType == FILE_EXTENSION_YAML)
	{
		if(asset_params->toMemory)
		{
			status.SetStatus(false, "Cannot load " + asset_params->resourceType + " from memory");
			return EvaluableNodeReference::Null();
		}
		return EvaluableNodeReference(EvaluableNodeYAMLTranslation::Load(asset_params->resourcePath, enm, status), true);
	}
	else if(asset_params->resourceType == FILE_EXTENSION_CSV)
	{
		if(asset_params->toMemory)
		{
			status.SetStatus(false, "Cannot load " + asset_params->resourceType + " from memory");
			return EvaluableNodeReference::Null();
		}
		return EvaluableNodeReference(FileSupportCSV::Load(asset_params->resourcePath, enm, status), true);
	}
	else if(asset_params->resourceType == FILE_EXTENSION_COMPRESSED_AMALGAM_CODE)
	{
		BinaryData compressed_data;
		// LoadStreamToBuffer reads the caml header and we must use it here.
		std::string error_msg;
		std::string version;
		bool success;
		if(asset_params->toMemory)
		{
			std::istringstream ins(asset_params->resourceContents);
			std::tie(error_msg, version, success) = LoadStreamToBuffer(ins, asset_params->resourceType, compressed_data);
		}
		else
		{
			std::ifstream inf(asset_params->resourcePath, std::ios::binary);
			std::tie(error_msg, version, success) = LoadStreamToBuffer<BinaryData>(inf, asset_params->resourceType, compressed_data);
		}

		if(!success)
		{
			status.SetStatus(false, error_msg, version);
			return EvaluableNodeReference::Null();
		}

		std::string code_string = DecompressString(compressed_data);

		auto [node, warnings, char_with_error, code_complete]
			= EvaluableNodeParsing::Parse(code_string, enm, asset_params->transactional,
			&asset_params->resourcePath, debugSources, asset_params->loadExternalFiles, parent_parser);
		for(auto &w : warnings)
			std::cerr << w << std::endl;
		return node;
	}
	else //just load the file as a string
	{
		if(asset_params->toMemory)
			return EvaluableNodeReference(enm->AllocNode(ENT_STRING, asset_params->resourceContents), true);
		std::string s;
		std::ifstream f(asset_params->resourcePath, std::fstream::binary | std::fstream::in);
		auto [error_msg, version, success] = LoadStreamToBuffer<std::string>(f, asset_params->resourceType, s);
		if(!success)
		{
			status.SetStatus(false, error_msg, version);
			return EvaluableNodeReference::Null();
		}
		return EvaluableNodeReference(enm->AllocNode(ENT_STRING, s), true);
	}
}

EntityExternalInterface::LoadEntityStatus AssetManager::LoadResourceViaTransactionalExecution(
	AssetParameters *asset_params, Entity *entity, Interpreter *calling_interpreter)
{
	std::string code_string;
	if(asset_params->resourceType == FILE_EXTENSION_AMALGAM)
	{
		if(asset_params->toMemory)
			code_string = asset_params->resourceContents;
		else
		{
			bool code_success = false;
			std::tie(code_string, code_success) = Platform_OpenFileAsString(asset_params->resourcePath);
			if(!code_success)
			{
				if(asset_params->resourceType == FILE_EXTENSION_AMALGAM)
					std::cerr << code_string << std::endl;
				return EntityExternalInterface::LoadEntityStatus(false, code_string);
			}
		}
	}
	else if(asset_params->resourceType == FILE_EXTENSION_COMPRESSED_AMALGAM_CODE)
	{
		BinaryData compressed_data;
		std::string error_msg;
		std::string version;
		bool success;
		if(asset_params->toMemory)
		{
			std::istringstream ins(asset_params->resourceContents);
			std::tie(error_msg, version, success) = LoadStreamToBuffer(ins, asset_params->resourceType, compressed_data);
		}
		else
		{
			std::ifstream inf(asset_params->resourcePath, std::ios::binary);
			std::tie(error_msg, version, success) = LoadStreamToBuffer(inf, asset_params->resourceType, compressed_data);
		}
		if(!success)
			return EntityExternalInterface::LoadEntityStatus(false, error_msg, version);

		code_string = DecompressString(compressed_data);
		if(code_string.size() == 0)
			return EntityExternalInterface::LoadEntityStatus(false, "No data found in file", version);
	}

	StringManipulation::RemoveBOMFromUTF8String(code_string);

	EvaluableNodeParsing::Parser::Buffers buffers;
	EvaluableNodeParsing::Parser parser(code_string, &entity->evaluableNodeManager, true,
		&asset_params->resourcePath, debugSources, asset_params->loadExternalFiles, nullptr, &buffers);

	auto [first_node, first_node_warnings, first_node_char_with_error] = parser.ParseFirstNode();
	for(auto &w : first_node_warnings)
		std::cerr << w << std::endl;

	//make sure it's a valid executable type
	if(EvaluableNode::IsNull(first_node) || !first_node->IsOrderedArray())
		return EntityExternalInterface::LoadEntityStatus(false, "No data found in file", "");

	EvaluableNodeReference args(entity->evaluableNodeManager.AllocNode(ENT_ASSOC), true);
	args->SetMappedChildNode(GetStringIdFromBuiltInStringId(ENBISI_create_new_entity), entity->evaluableNodeManager.AllocNode(false));
	args->SetMappedChildNode(GetStringIdFromBuiltInStringId(ENBISI_require_version_compatibility),
		entity->evaluableNodeManager.AllocNode(asset_params->requireVersionCompatibility));
	auto scope_stack = Interpreter::ConvertArgsToScopeStack(args, entity->evaluableNodeManager);

	auto first_node_type = first_node->GetType();
	if(first_node_type == ENT_LET || first_node_type == ENT_DECLARE)
	{
		auto [assoc_node, assoc_warnings, assoc_char_with_error] = parser.ParseNextTransactionalBlock();
		for(auto &w : assoc_warnings)
			std::cerr << w << std::endl;

		if(EvaluableNode::IsAssociativeArray(assoc_node))
		{
			if(first_node_type == ENT_LET)
			{
				scope_stack.push_back(assoc_node);
			}
			else //first_node_type == ENT_DECLARE
			{
				first_node->AppendOrderedChildNode(assoc_node);

				//make a copy of scope_stack since ExecuteOnEntity will consume it
				std::vector<EvaluableNode *> scope_stack_copy(scope_stack);
				entity->ExecuteOnEntity(first_node, &scope_stack_copy, calling_interpreter);
			}
		}
	}

	entity->evaluableNodeManager.FreeNode(first_node);

	while(!parser.ParsedAllTransactionalBlocks())
	{
		auto [node, warnings, char_with_error] = parser.ParseNextTransactionalBlock();
		for(auto &w : warnings)
			std::cerr << w << std::endl;

		//make a copy of scope_stack since ExecuteOnEntity will consume it
		std::vector<EvaluableNode *> scope_stack_copy(scope_stack);
		entity->ExecuteOnEntity(node, &scope_stack_copy, calling_interpreter);
	}

	//check the version from the stack rather than return, since transactional files may be missing the last return
	EntityExternalInterface::LoadEntityStatus load_status(true, "", "");
	EvaluableNode **version_node = args->GetMappedChildNode(GetStringIdFromBuiltInStringId(ENBISI_amlg_version));
	if(version_node != nullptr && *version_node != nullptr && (*version_node)->GetType() == ENT_STRING)
	{
		std::string_view version_string = (*version_node)->GetStringView();
		auto [error_message, success] = AssetManager::ValidateVersionAgainstAmalgam(version_string);
		load_status.SetStatus(success || !asset_params->requireVersionCompatibility, error_message, version_string);
	}

	entity->evaluableNodeManager.FreeNode(args);

	return load_status;
}

bool AssetManager::StoreResource(EvaluableNode *code, AssetParameters *asset_params, EvaluableNodeManager *enm)
{
	//store the entity based on file_type
	if(asset_params->resourceType == FILE_EXTENSION_AMALGAM || asset_params->resourceType == FILE_EXTENSION_AMLG_METADATA)
	{
		std::string code_string = EvaluableNodeParsing::Unparse(code, asset_params->prettyPrint, true, asset_params->sortKeys);
		if(asset_params->toMemory)
			asset_params->resourceContents = std::move(code_string);
		else
		{
			std::ofstream outf(asset_params->resourcePath, std::ios::out | std::ios::binary);
			if(!outf.good())
				return false;
			outf.write(code_string.c_str(), code_string.size());
		}
		return true;
	}
	else if(asset_params->resourceType == FILE_EXTENSION_JSON)
	{
		if(asset_params->toMemory)
			return false;
		return EvaluableNodeJSONTranslation::Store(code, asset_params->resourcePath, enm, asset_params->sortKeys);
	}
	else if(asset_params->resourceType == FILE_EXTENSION_YAML)
	{
		if(asset_params->toMemory)
			return false;
		return EvaluableNodeYAMLTranslation::Store(code, asset_params->resourcePath, enm, asset_params->sortKeys);
	}
	else if(asset_params->resourceType == FILE_EXTENSION_CSV)
	{
		if(asset_params->toMemory)
			return false;
		return FileSupportCSV::Store(code, asset_params->resourcePath, enm);
	}
	else if(asset_params->resourceType == FILE_EXTENSION_COMPRESSED_AMALGAM_CODE)
	{
		std::string code_string = EvaluableNodeParsing::Unparse(code, asset_params->prettyPrint, true, asset_params->sortKeys);
		auto [compressed_data, huffman_tree] = CompressString(code_string);
		delete huffman_tree;
		// StoreFileFromBuffer() writes the caml header and we must use it here.
		if(asset_params->toMemory)
		{
			std::ostringstream outs;
			bool result = StoreFileFromBuffer(outs, asset_params->resourceType, compressed_data);
			asset_params->resourceContents = outs.str();
			return result;
		}
		else
		{
			std::ofstream outf(asset_params->resourcePath, std::ios::out | std::ios::binary);
			return StoreFileFromBuffer(outf, asset_params->resourceType, compressed_data);
		}
	}
	else //binary string
	{
		if(code == nullptr || code->GetType() != ENT_STRING)
			return false;

		std::string_view s = code->GetStringView();
		if(asset_params->toMemory)
		{
			asset_params->resourceContents = s;
		}
		else
		{
			std::ofstream outf(asset_params->resourcePath, std::ios::out | std::ios::binary);
			return StoreFileFromBuffer(outf, asset_params->resourceType, s);
		}
	}

	return false;
}

Entity *AssetManager::LoadEntityFromResource(AssetParametersRef &asset_params, bool persistent,
	std::string default_random_seed, Interpreter *calling_interpreter, EntityExternalInterface::LoadEntityStatus &status)
{
	Entity *new_entity = new Entity();
	new_entity->SetRandomState(default_random_seed, true);

	if(asset_params->executeOnLoad && asset_params->transactional)
	{
		asset_params->topEntity = new_entity;

		status = LoadResourceViaTransactionalExecution(asset_params.get(), new_entity, calling_interpreter);
		if(!status.loaded)
		{
			delete new_entity;
			return nullptr;
		}

		if(persistent)
		{
			asset_params->flatten = true;
			bool store_successful = StoreEntityToResource(new_entity, asset_params, true, true);
			if(!store_successful)
			{
				delete new_entity;
				return nullptr;
			}
		}

		return new_entity;
	}

	EvaluableNodeReference code = LoadResource(asset_params.get(), &new_entity->evaluableNodeManager, status);

	if(!status.loaded)
	{
		delete new_entity;
		return nullptr;
	}

	if(asset_params->executeOnLoad)
	{
		asset_params->topEntity = new_entity;

		EvaluableNodeReference args(new_entity->evaluableNodeManager.AllocNode(ENT_ASSOC), true);
		args->SetMappedChildNode(GetStringIdFromBuiltInStringId(ENBISI_create_new_entity), new_entity->evaluableNodeManager.AllocNode(false));
		args->SetMappedChildNode(GetStringIdFromBuiltInStringId(ENBISI_require_version_compatibility),
			new_entity->evaluableNodeManager.AllocNode(asset_params->requireVersionCompatibility));
		auto scope_stack = Interpreter::ConvertArgsToScopeStack(args, new_entity->evaluableNodeManager);

		EvaluableNodeReference result = new_entity->ExecuteOnEntity(code, &scope_stack, calling_interpreter);

		//if returned null, return comment as the error
		if(EvaluableNode::IsNull(result))
		{
			std::string error_string = "Error, null returned from executing loaded code.";
			if(result != nullptr)
				error_string = result->GetCommentsString();

			status.SetStatus(false, error_string);
			delete new_entity;
			return nullptr;
		}

		new_entity->evaluableNodeManager.FreeNode(args);

		if(persistent)
			SetEntityPersistenceForFlattenedEntity(new_entity, asset_params);

		return new_entity;
	}

	new_entity->SetRoot(code, true);

	//all of steps beyond this depend on loading an entity from disk
	if(asset_params->toMemory)
		return new_entity;

	if(asset_params->resourceType == FILE_EXTENSION_AMALGAM)
	{
		//load any metadata like random seed
		AssetParametersRef metadata_asset_params = asset_params->CreateAssetParametersForAssociatedResource(FILE_EXTENSION_AMLG_METADATA);
		EntityExternalInterface::LoadEntityStatus metadata_status;
		EvaluableNodeReference metadata = LoadResource(metadata_asset_params.get(), &new_entity->evaluableNodeManager, metadata_status);
		if(metadata_status.loaded)
		{
			if(EvaluableNode::IsAssociativeArray(metadata))
			{
				EvaluableNode **seed = metadata->GetMappedChildNode(GetStringIdFromBuiltInStringId(ENBISI_rand_seed));
				if(seed != nullptr && (*seed)->GetType() == ENT_STRING)
				{
					default_random_seed = (*seed)->GetStringView();
					new_entity->SetRandomState(default_random_seed, true);
				}

				EvaluableNode **version_node = metadata->GetMappedChildNode(GetStringIdFromBuiltInStringId(ENBISI_version));
				if(version_node != nullptr && (*version_node)->GetType() == ENT_STRING)
				{
					std::string_view version_str = (*version_node)->GetStringView();
					auto [error_message, success] = AssetManager::ValidateVersionAgainstAmalgam(version_str);
					if(!success)
					{
						//fail on mismatch if requireVersionCompatibility
						status.SetStatus(!asset_params->requireVersionCompatibility, error_message, version_str);
						if(asset_params->requireVersionCompatibility)
						{
							delete new_entity;
							return nullptr;
						}
					}
				}
			}

			new_entity->evaluableNodeManager.FreeNodeTree(metadata);
		}
	}

	if(persistent)
		SetEntityPersistence(new_entity, asset_params);

	//load contained entities

	//iterate over all files in directory
	std::string contained_entities_directory = asset_params->resourceBasePath + "/";
	std::vector<std::string> file_names;
	Platform_GetFileNamesOfType(file_names, contained_entities_directory, asset_params->extension);
	for(auto &f : file_names)
	{
		std::string ce_path, ce_file_base, ce_extension;
		Platform_SeparatePathFileExtension(f, ce_path, ce_file_base, ce_extension);

		std::string entity_name;
		if(asset_params->escapeContainedResourceNames)
			entity_name = FilenameEscapeProcessor::SafeUnescapeFilename(ce_file_base);
		else
			entity_name = ce_file_base;

		std::string default_seed = new_entity->CreateRandomStreamFromStringAndRand(entity_name);

		std::string ce_resource_base_path = contained_entities_directory + ce_file_base;
		AssetParametersRef ce_asset_params
			= asset_params->CreateAssetParametersForContainedResourceByResourceBasePath(ce_resource_base_path);

		Entity *contained_entity = LoadEntityFromResource(ce_asset_params, persistent,
			default_seed, calling_interpreter, status);

		if(!status.loaded)
		{
			delete new_entity;
			return nullptr;
		}

	#ifdef AMALGAM_MEMORY_INTEGRITY
		contained_entity->VerifyEvaluableNodeIntegrity();
	#endif


		new_entity->AddContainedEntity(contained_entity, entity_name);
	}

	return new_entity;
}

void AssetManager::CreateEntity(Entity *entity)
{
	if(entity == nullptr)
		return;

#ifdef MULTITHREAD_SUPPORT
	Concurrency::WriteLock lock(persistentEntitiesMutex);
#endif

	Entity *container = entity->GetContainer();
	auto pe_entry = persistentEntities.find(container);
	if(pe_entry == end(persistentEntities))
		return;
	auto &container_asset_params = pe_entry->second;

	//if flattened, then just need to update it or the appropriate container
	if(container_asset_params->flatten)
	{
		if(container_asset_params->writeListener != nullptr)
			container_asset_params->writeListener->LogCreateEntity(entity);

		SetEntityPersistenceForFlattenedEntity(entity, container_asset_params);
	}
	else
	{
		AssetParametersRef ce_asset_params
			= container_asset_params->CreateAssetParametersForContainedResourceByEntityId(entity->GetId());

		EnsureEntityToResourceCanContainEntities(container_asset_params.get());
		StoreEntityToResource(entity, ce_asset_params, true, true, false);
	}
}

void AssetManager::SetEntityPermissions(Entity *entity,
	ExecutionPermissions permissions_to_set, ExecutionPermissions permission_values)
{
	if(entity == nullptr)
		return;

#ifdef MULTITHREAD_SUPPORT
	Concurrency::WriteLock lock(entityPermissionsMutex);
#endif

	auto entity_perms_entry = entityPermissions.find(entity);

	//if no entry and there are active permissions, then make an entry
	if(entity_perms_entry == end(entityPermissions))
	{
		if(permissions_to_set.allPermissions & permission_values.allPermissions)
			entityPermissions.emplace(entity, permission_values);
		return;
	}

	//there exists a record; clear the permissions being set and set any that are allowed
	auto &entity_permissions = entity_perms_entry->second;
	entity_permissions.allPermissions &= ~permissions_to_set.allPermissions;
	entity_permissions.allPermissions |= permission_values.allPermissions;

	//if no permissions left, erase entry
	if(entity_permissions.allPermissions == 0)
		entityPermissions.erase(entity_perms_entry);
}

std::pair<std::string, bool> AssetManager::ValidateVersionAgainstAmalgam(std::string_view version,
	bool print_warnings)
{
	auto sem_ver = StringManipulation::Split(version, '-'); //split on postfix
	auto version_split = StringManipulation::Split(sem_ver[0], '.'); //ignore postfix
	if(version_split.size() != 3)
		return {"Error: Invalid version number", false};

	std::string message;

	uint32_t major = atoi(version_split[0].c_str());
	uint32_t minor = atoi(version_split[1].c_str());
	uint32_t patch = atoi(version_split[2].c_str());
	auto dev_build = std::string(AMALGAM_VERSION_SUFFIX);
	if(!dev_build.empty()
		|| (AMALGAM_VERSION_MAJOR == 0 && AMALGAM_VERSION_MINOR == 0 && AMALGAM_VERSION_PATCH == 0))
	{
		// dev builds don't check versions
	}
	else if(major == 0 && minor == 0 && patch == 0)
	{
		message = "Warning: Parsing Amalgam generated from an unversioned debug build";
	}
	else if(
		(major > AMALGAM_VERSION_MAJOR) ||
		(major == AMALGAM_VERSION_MAJOR && minor > AMALGAM_VERSION_MINOR) ||
		(major == AMALGAM_VERSION_MAJOR && minor == AMALGAM_VERSION_MINOR && patch > AMALGAM_VERSION_PATCH))
	{
		message = "Warning: Parsing an Amalgam file that is more recent than the current version may not function properly unless performing a downgrade migration";
	}
	else if(AMALGAM_VERSION_MAJOR > major)
	{
		message = "Warning: Parsing an Amalgam file that is older than the current major version may not function properly unless performing an upgrade migration";
	}

	if(print_warnings && !message.empty())
		std::cerr << message << ", version=" << version << std::endl;

	return {message, true};
}

std::string AssetManager::GetEvaluableNodeSourceFromComments(EvaluableNode *en)
{
	std::string source;
	if(asset_manager.debugSources)
	{
		if(en->HasComments())
		{
			auto comment = en->GetCommentsString();
			auto first_line_end = comment.find('\n');
			if(first_line_end == std::string::npos)
				source = comment;
			else //copy up until newline
			{
				source = comment.substr(0, first_line_end);
				if(source.size() > 0 && source.back() == '\r')
					source.pop_back();
			}

			source += ": ";
		}
	}

	return source;
}

void AssetManager::DestroyPersistentEntity(Entity *entity)
{
	auto pe_entry = persistentEntities.find(entity);
	if(pe_entry == end(persistentEntities))
		return;
	auto &asset_params = pe_entry->second;

	//if flattened, then just need to update it or the appropriate container
	if(asset_params->flatten)
	{
		if(asset_params->writeListener != nullptr)
		{
			if(asset_params->topEntity == entity)
			{
				asset_params->writeListener.reset();

				//delete file
				std::error_code ec;
				std::filesystem::remove(asset_params->resourcePath, ec);
				if(ec)
					std::cerr << "Could not remove file: " << asset_params->resourcePath << std::endl;
			}
			else
			{
				asset_params->writeListener->LogDestroyEntity(entity);
			}
		}
	}
	else
	{
		//delete files
		std::error_code ec;
		std::filesystem::remove(asset_params->resourcePath, ec);
		if(ec)
			std::cerr << "Could not remove file: " << asset_params->resourcePath << std::endl;

		if(asset_params->resourceType == FILE_EXTENSION_AMALGAM)
			std::filesystem::remove(asset_params->resourceBasePath + "." + FILE_EXTENSION_AMLG_METADATA, ec);

		//remove directory and all contents if it exists
		std::filesystem::remove_all(asset_params->resourceBasePath, ec);
	}

	DeepClearEntityPersistenceRecurse(entity);
}

void AssetManager::RemoveAllPermissions(Entity *entity)
{
	for(auto contained_entity : entity->GetContainedEntities())
		RemoveAllPermissions(contained_entity);

	SetEntityPermissions(entity, ExecutionPermissions::AllPermissions(), ExecutionPermissions());
}
