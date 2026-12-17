//project headers:
#include "Amalgam.h"
#include "AmalgamVersion.h"
#include "AssetManager.h"
#include "Concurrency.h"
#include "Entity.h"
#include "EntityExternalInterface.h"
#include "EntityQueries.h"
#include "EntityWriteListener.h"
#include "EvaluableNode.h"
#include "EvaluableNodeTreeFunctions.h"
#include "Interpreter.h"
#include "Parser.h"
#include "PerformanceProfiler.h"
#include "PlatformSpecific.h"

//system headers:
#include <iostream>
#include <filesystem>
#include <fstream>
#include <string>
#include <sstream>

//function prototypes for alternative main functions in respective files
int32_t RunAmalgamTrace(std::istream *in_stream, std::ostream *out_stream, std::string &rand_seed);
int32_t RunAmalgamLanguageValidation();

//usage:
// Note: spaces in raw string are correct, do not replace with tabs
static std::string GetUsage()
{
	std::stringstream usage;
	usage
		<< "Amalgam Interpreter (" << AMALGAM_VERSION_STRING << ") - " << GetConcurrencyTypeString() << std::endl
		<<
		R"(Usage: amalgam [options] [file]

Options:
    -h, --help       Show help

    -v, --version    Shows version.

    -q, --quiet      Silences all stdio.

    -l [file]        Specifies a log file.

    -s [seed]        Specifies a particular random number seed. Can be any alphanumeric string.

    -t [file]        Specifies a code-based transaction log file.

    --repl           Executes with a run-eval-print loop. Default mode if file is not specified,
                     but --repl can be used with a file and will run the loop on the entity loaded
                     from the file.

    --p-opcodes      Displays engine profiling information for opcodes upon completion (one profiling
                     type allowed at a time); when used with --debug-sources, reports line numbers.
                     Note that debugging and profiling cannot both be enabled simultaneously.

    --p-labels       Displays engine profiling information for labels upon completion (one profiling
                     type allowed at a time).  Note that debugging and profiling cannot both be
                     enabled simultaneously.

    --p-count [number]
                     When used with --p-opcodes or --p-labels, specifies the count of the top profile
                     information elements to display; the default is 20 for command line, all when
                     --p-file is specified.

    --p-file [file]  When used with --p-opcodes or --p-labels, writes the profile information to a file.

    --permissions [permissions]
                     Sets the permission for the file being run.  By default all permissions are granted.
                     Permissions is a string that can consist of +xyz... or -xyz..., where x, y, and z are
                     letters that correspond to each permission.  If it starts with a +, then it assumes
                     no permissions and adds those, if it starts with a - it assumes all permissions are set
                     and removes those listed.  The letters for each permission are:
                         o: std_out_and_std_err
                         i: std_in
                         l: load
                         s: store
                         e: environment
                         a: alter_performance
                         x: system (e[x]ecute)
                     For example, -xe would yield all permissions but remove environment and system permissions,
                     whereas +io would only allow console input and output.

    --max-node-operations [number]
                     Specifies the maximum number of nodes that can be executed.  If the limit is exceeded,
                     execution will halt and a null will be returned.  If run with --repl, it will be the
                     maximum per command entered.

    --max-node-allocations [number]
                     Specifies the maximum number of nodes that can be allocated.  If the limit is exceeded,
                     execution will halt and a null will be returned.

    --max-operations-depth [number]
                     Specifies the maximum depth that nested opcodes will be called.  If the limit is exceeded,
                     execution will halt and a null will be returned.

    --max-entities [number]
                     Specifies the maximum total number of entities that can be created.  If the limit is exceeded,
                     the next entity will not be created.

    --max-entity-depth [number]
                     Specifies the maximum depth that nested entities can be created.  If the limit is exceeded,
                     the next entity will not be created.

    --max-entity-id-len [number]
                     Specifies the maximum length of an entity id.  If the limit is exceeded, the entity will
                     not be created.

    --debug          When specified, begins in debugging mode.  Note that debugging and profiling cannot
                     both be enabled simultaneously.

    --debug-minimal  When specified, begins in debugging mode with minimal output while stepping.

    --debug-sources  When specified, prepends all node comments with the source of the node when applicable.

    --warn-on-undefined
                     When specified, amalgam will emit warnings for undefined variables.  When used with
                     --debug-sources, reports line numbers

    --trace          Uses commands via stdio to act as if it were being called as a library.

    --tracefile [file]
                     Like trace, but pulls the data from the file specified.

    --min_gc_nodes_threshold
                     Sets the minimum number of nodes before which garbage collection can be triggered.

    --max_gc_nodes_threshold
                     Sets the maximum number of nodes allowed after which will trigger garbage collection.

    --extra_memory_capacity_factor
                     Sets the amount of room to leave free when performing garbage collection as a multiple of the working set.

    --min_memory_retention_factor
                     Sets the percent of storage to always keep after each garbage collection to gracefully handle intermittent memory spikes.

    --alloc_expansion_factor
                     Sets the amount of extra memory to allocate to reduce reallocations.

    --validate-amalgam
                     Runs a test suite, validating the opcodes and running unit tests based on examples
                     in documentation as well as additional stress tests.  Will report any issues found.
)";

	//additional compiler defined options
	usage
	#if defined(MULTITHREAD_SUPPORT) || defined(_OPENMP)
		<< std::endl
		<< "    --numthreads [number]" << std::endl
		<< "                     Maximum number of threads to use (if unspecified or set to zero, may use unlimited)" << std::endl
	#endif
		<< std::endl;

	return usage.str();
}

//parses the permissions string and returns the permissions parsed
static ExecutionPermissions ParsePermissionsCommandLineParam(std::string_view permissions_str)
{
	if(permissions_str.empty())
		return ExecutionPermissions::AllPermissions();

	//start with no permissions, but if removing permissions, then start with all
	ExecutionPermissions permissions;
	bool add_permissions = true;
	size_t permission_letters_start = 0;
	if(permissions_str[0] == '+')
	{
		permission_letters_start++;
	}
	else if(permissions_str[0] == '-')
	{
		permissions = ExecutionPermissions::AllPermissions();
		add_permissions = false;
		permission_letters_start++;
	}

	// Iterate over the permission characters in the input string
	for(size_t i = permission_letters_start; i < permissions_str.size(); i++)
	{
		switch(permissions_str[i])
		{
		case 'o': permissions.SetPermission(ExecutionPermissions::Permission::STD_OUT_AND_STD_ERR, add_permissions);	break;
		case 'i': permissions.SetPermission(ExecutionPermissions::Permission::STD_IN, add_permissions);	break;
		case 'l': permissions.SetPermission(ExecutionPermissions::Permission::LOAD, add_permissions);	break;
		case 's': permissions.SetPermission(ExecutionPermissions::Permission::STORE, add_permissions);	break;
		case 'e': permissions.SetPermission(ExecutionPermissions::Permission::ENVIRONMENT, add_permissions);	break;
		case 'a': permissions.SetPermission(ExecutionPermissions::Permission::ALTER_PERFORMANCE, add_permissions);	break;
		case 'x': permissions.SetPermission(ExecutionPermissions::Permission::SYSTEM, add_permissions);	break;
		default:  std::cerr << "Invalid permission character: '" << permissions_str[i] << "'" << std::endl;
		}
	}

	return permissions;
}

//main
PLATFORM_MAIN_CONSOLE
{
	PLATFORM_ARGS_CONSOLE;

	//run options
	bool debug_state = false;
	bool debug_minimal = false;
	bool debug_sources = false;
	bool warn_on_undefined = false;
	bool profile_opcodes = false;
	bool profile_labels = false;
	bool run_as_repl = false;
	size_t profile_count = 0;
	std::string profile_out_file;
	bool run_trace = false;
	bool run_tracefile = false;
	bool run_validate_amalgam = false;
	std::string tracefile;
	std::string amlg_file_to_run;
	bool print_to_stdio = true;
	std::string write_log_filename;
	std::string print_log_filename;
#if defined(MULTITHREAD_SUPPORT) || defined(_OPENMP)
	size_t num_threads = 0;
#endif
	size_t max_exec_count = 0;
	size_t max_alloc = 0;
	size_t max_exec_depth = 0;
	size_t max_entities = 0;
	size_t max_entity_depth = 0;
	size_t max_entity_id_len = 0;

	ExecutionPermissions entity_permissions = ExecutionPermissions::AllPermissions();
	bool debug_internal_memory = Platform_IsDebuggerPresent();

	std::string rand_seed;
	if(Platform_IsDebuggerPresent())
		rand_seed = "01234567890123456789012345";

	//parameters to be passed into the code being run
	std::string interpreter_path{args[0]};
	std::vector<std::string> passthrough_params;
	passthrough_params.emplace_back(""); //add placeholder for script name

	for(size_t i = 1; i < args.size(); i++)
	{
		if(args[i] == "-h" || args[i] == "--help")
		{
			std::cout << GetUsage();
			return 0;
		}
		else if(args[i] == "-v" || args[i] == "--version")
		{
			std::cout << AMALGAM_VERSION_STRING << std::endl;
			return 0;
		}
		else if(args[i] == "-q" || args[i] == "--quiet")
			print_to_stdio = false;
		else if(args[i] == "-l" && i + 1 < args.size())
			print_log_filename = args[++i];
		else if(args[i] == "-s" && i + 1 < args.size())
			rand_seed = args[++i];
		else if(args[i] == "-t" && i + 1 < args.size())
			write_log_filename = args[++i];
		else if(args[i] == "--repl")
			run_as_repl = true;
		else if(args[i] == "--p-opcodes")
			profile_opcodes = true;
		else if(args[i] == "--p-labels")
			profile_labels = true;
		else if(args[i] == "--p-count" && i + 1 < args.size())
			profile_count = std::max<size_t>(std::atoi(args[++i].data()), 0);
		else if(args[i] == "--p-file" && i + 1 < args.size())
			profile_out_file = args[++i];
		else if(args[i] == "--max-node-operations" && i + 1 < args.size())
			max_exec_count = std::max<size_t>(std::atoi(args[++i].data()), 0);
		else if(args[i] == "--max-node-allocations" && i + 1 < args.size())
			max_alloc = std::max<size_t>(std::atoi(args[++i].data()), 0);
		else if(args[i] == "--max-operations-depth" && i + 1 < args.size())
			max_exec_depth = std::max<size_t>(std::atoi(args[++i].data()), 0);
		else if(args[i] == "--max-entities" && i + 1 < args.size())
			max_entities = std::max<size_t>(std::atoi(args[++i].data()), 0);
		else if(args[i] == "--max-entity-depth" && i + 1 < args.size())
			max_entity_depth = std::max<size_t>(std::atoi(args[++i].data()), 0);
		else if(args[i] == "--max-entity-id-len" && i + 1 < args.size())
			max_entity_id_len = std::max<size_t>(std::atoi(args[++i].data()), 0);
		else if(args[i] == "--debug")
			debug_state = true;
		else if(args[i] == "--debug-minimal")
		{
			debug_state = true;
			debug_minimal = true;
		}
		else if(args[i] == "--debug-sources")
			debug_sources = true;
		else if(args[i] == "--warn-on-undefined")
			warn_on_undefined = true;
		else if(args[i] == "--trace")
			run_trace = true;
		else if(args[i] == "--tracefile" && i + 1 < args.size())
		{
			run_tracefile = true;
			tracefile = args[++i];
		}
		else if(args[i] == "--min_gc_nodes_threshold" && i + 1 < args.size())
		{
			EvaluableNodeManager::minGarbageCollectionNodesThreshold = std::atoi(args[++i].data());
		}
		else if(args[i] == "--max_gc_nodes_threshold" && i + 1 < args.size())
		{
			EvaluableNodeManager::maxGarbageCollectionNodesThreshold = std::atoi(args[++i].data());
		}
		else if(args[i] == "--extra_memory_capacity_factor" && i + 1 < args.size())
		{
			float value_num = static_cast<float>(std::atof(args[++i].data()));
			if(value_num >= 1.0 && value_num < 1e9)
				EvaluableNodeManager::extraMemoryCapacityFactor = value_num;
		}
		else if(args[i] == "--min_memory_retention_factor" && i + 1 < args.size())
		{
			float value_num = static_cast<float>(std::atof(args[++i].data()));
			if(value_num >= 0 && value_num <= 1)
				EvaluableNodeManager::minMemoryRetentionFactor = value_num;
		}
		else if(args[i] == "--alloc_expansion_factor" && i + 1 < args.size())
		{
			float value_num = static_cast<float>(std::atof(args[++i].data()));
			if(value_num >= 1.0 && value_num < 1e9)
				EvaluableNodeManager::allocExpansionFactor = value_num;
		}
		else if(args[i] == "--validate-amalgam")
			run_validate_amalgam = true;
	#if defined(MULTITHREAD_SUPPORT) || defined(_OPENMP)
		else if(args[i] == "--numthreads")
			num_threads = static_cast<size_t>(std::max(std::atoi(args[++i].data()), 0));
	#endif
		else if(args[i] == "--debug-no-sbfds")
		{
			//parameter for internal debugging only -- intentionally not listed in documentation
			_enable_SBF_datastore = false;
		}
		else if(args[i] == "--debug-internal-memory")
		{
			//parameter for internal debugging only -- intentionally not listed in documentation
			debug_internal_memory = true;
		}
		else if(args[i] == "--permissions" && i + 1 < args.size())
		{
			entity_permissions = ParsePermissionsCommandLineParam(args[++i]);
		}
		else if(amlg_file_to_run == "")
		{
			//if relative path, prepend current working dir to make absolute path
			//path is not converted to canonical path to preserve user's input
			std::filesystem::path file(args[i]);
			if(file.is_relative())
				file = std::filesystem::current_path() / file;

			amlg_file_to_run = file.string();
			passthrough_params[0] = amlg_file_to_run;
		}
		else //add on to passthrough params
			passthrough_params.emplace_back(args[i]);
	}

#if defined(MULTITHREAD_SUPPORT) || defined(_OPENMP)
	Concurrency::SetMaxNumThreads(num_threads);
#endif

	//process interpreter constraints
	InterpreterConstraints interpreter_constraints;
	interpreter_constraints.maxNodeOperations = max_exec_count;
	interpreter_constraints.maxNumAllocatedNodes = max_alloc;
	interpreter_constraints.maxOperationDepth = max_exec_depth;

	if(max_entities > 0)
	{
		interpreter_constraints.constrainMaxContainedEntities = true;
		interpreter_constraints.maxContainedEntities = max_entities;
	}

	if(max_entity_depth)
	{
		interpreter_constraints.constrainMaxContainedEntityDepth = true;
		interpreter_constraints.maxContainedEntityDepth = max_entity_depth;
	}

	interpreter_constraints.maxEntityIdLength = max_entity_id_len;

	InterpreterConstraints *interpreter_constraints_ptr = nullptr;
	if(interpreter_constraints.AnyActiveConstraints())
		interpreter_constraints_ptr = &interpreter_constraints;

	//debugging information
	if(debug_state)
	{
		Interpreter::SetDebuggingState(true);
		Interpreter::InitializeDebuggingInterruptHandler();
	}

	if(debug_sources)
		asset_manager.debugSources = true;

	asset_manager.warnOnUndefined = warn_on_undefined;

	if(debug_minimal)
		asset_manager.debugMinimal = true;

	//use repl flow if no file specified
	if(amlg_file_to_run == "")
		run_as_repl = true;

	if(profile_opcodes)
		Interpreter::SetOpcodeProfilingState(true);

	if(profile_labels)
		Interpreter::SetLabelProfilingState(true);

	if(rand_seed.empty())
	{
		rand_seed.resize(RandomStream::randStateStringifiedSizeInBytes);
		Platform_GenerateSecureRandomData(rand_seed.data(), RandomStream::randStateStringifiedSizeInBytes);
	}

	if(run_trace)
	{
		return RunAmalgamTrace(&std::cin, &std::cout, rand_seed);
	}
	else if(run_tracefile)
	{
		std::ifstream trace_stream(tracefile);
		int return_val = RunAmalgamTrace(&trace_stream, &std::cout, rand_seed);

		if(profile_opcodes || profile_labels)
			PerformanceProfiler::PrintProfilingInformation(profile_out_file, profile_count);

		return return_val;
	}
	else if(run_validate_amalgam)
	{
		return RunAmalgamLanguageValidation();
	}
	else //run the standard amlg command line interface
	{
		Entity *entity = nullptr;
		if(amlg_file_to_run != "")
		{
			EntityExternalInterface::LoadEntityStatus status;
			AssetManager::AssetParametersRef asset_params
				= std::make_shared<AssetManager::AssetParameters>(amlg_file_to_run, "", true);

			entity = asset_manager.LoadEntityFromResource(asset_params, false, rand_seed, nullptr, status);

		#ifdef AMALGAM_MEMORY_INTEGRITY
			if(entity != nullptr)
				entity->VerifyEvaluableNodeIntegrity();
		#endif

			if(!status.loaded)
				return 1;
		}
		else
		{
			entity = new Entity();
		}

		if(entity == nullptr)
			return 1;

		entity->SetPermissions(ExecutionPermissions::AllPermissions(), entity_permissions, true);

		PrintListener *print_listener = nullptr;
		std::vector<EntityWriteListener *> write_listeners;

		if(Platform_IsDebuggerPresent())
		{
			print_listener = new PrintListener("out.txt", print_to_stdio);
		}
		else if(print_log_filename != "" || print_to_stdio)
		{
			print_listener = new PrintListener(print_log_filename, print_to_stdio);
		}

		if(write_log_filename != "")
		{
			std::unique_ptr<std::ostream> log_file = std::make_unique<std::ofstream>(write_log_filename, std::ios::binary);
			EntityWriteListener *write_log = new EntityWriteListener(entity, std::move(log_file), false, false, false);
			write_listeners.push_back(write_log);
		}

		//transform args into args variable
		EvaluableNode *args_node = entity->evaluableNodeManager.AllocNode(ENT_ASSOC);
		std::vector<EvaluableNode *> scope_stack;
		scope_stack.push_back(args_node);

		//top-level stack variable holding argv
		args_node->SetMappedChildNode("argv", CreateListOfStringsFromIteratorAndFunction(passthrough_params,
			&entity->evaluableNodeManager, [](auto s) { return s; }));

		//set need cycle check because things may be assigned
		args_node->SetNeedCycleCheck(true);

		//top-level stack variable holding path to interpreter
		EvaluableNode *interpreter_node = entity->evaluableNodeManager.AllocNode(ENT_STRING);
		interpreter_node->SetStringValue(interpreter_path);
		args_node->SetMappedChildNode("interpreter", interpreter_node);

		//execute the entity
		if(!run_as_repl)
		{
			//don't need a return value
			auto result = entity->Execute(StringInternPool::NOT_A_STRING_ID, &scope_stack, false, nullptr,
				&write_listeners, print_listener, interpreter_constraints_ptr,
				EvaluableNodeRequestedValueTypes::Type::NULL_VALUE);

			entity->evaluableNodeManager.FreeNodeTreeIfPossible(result);
		}
		else //repl
		{
			std::cout << "Amalgam " << AMALGAM_VERSION_STRING << " - " << GetConcurrencyTypeString()
				<< " build running read-execute-print loop" << std::endl;
			std::cout << "Incomplete lines will be prompted for completed code with ...,"
				<< " and ending a line with \\ will expect a multiline command."
				<< "  (conclude) will exit, and (print (help)) will offer help information."
				<< "  Run the executable with --help for command-line options." << std::endl;

			std::string input;
			std::string line;
			bool running = true;
			while(running)
			{
				std::cout << ">>> ";
				input.clear();

				//if EOF, exit
				if(!std::getline(std::cin, line))
					break;
				input = line;

				while(!input.empty())
				{
					//find last non‑space character
					std::size_t last = input.find_last_not_of(" \t\r\n");
					if(last == std::string::npos)
						break;

					if(input[last] == '\\')
					{
						input.erase(last);
						std::cout << "... ";
						if(!std::getline(std::cin, line))
							break;

						input += '\n' + line;
					}
					else //no trailing backslash
					{
						break;
					}
				}

				auto [code, warnings, char_with_error, code_complete]
					= EvaluableNodeParsing::Parse(input, &entity->evaluableNodeManager, false, &amlg_file_to_run, debug_sources, true);

				//if the parser reports the code is incomplete, keep prompting
				while(!code_complete)
				{
					std::cout << "... ";
					//break if EOF
					if(!std::getline(std::cin, line))
						break;
					input += '\n' + line;

					std::tie(code, warnings, char_with_error, code_complete)
						= EvaluableNodeParsing::Parse(input, &entity->evaluableNodeManager, false, &amlg_file_to_run, debug_sources, true);
				}

				for(auto &w : warnings)
					std::cerr << w << std::endl;

				auto result = entity->ExecuteOnEntity(code, &scope_stack, nullptr,
					&write_listeners, print_listener, interpreter_constraints_ptr);
				std::cout << EvaluableNodeParsing::Unparse(result, true, true, false);
				running = !(result != nullptr && result->GetType() == ENT_CONCLUDE);
				entity->evaluableNodeManager.FreeNodeTreeIfPossible(result);
			}
		}

		int return_val = 0;

		//detect memory leaks for debugging
		// the entity should have one reference left, which is the entity's code itself
		if(entity->AreAnyInterpretersRunning())
		{
			std::cerr << "Error, active interpreters are still running." << std::endl;
			return_val = -1;
		}

		if(profile_opcodes || profile_labels)
			PerformanceProfiler::PrintProfilingInformation(profile_out_file, profile_count);

		if(debug_internal_memory)
		{
			auto nodes_used = entity->evaluableNodeManager.GetNumberOfUsedNodes();
			auto nodes_free = entity->evaluableNodeManager.GetNumberOfUnusedNodes();
			std::cout << "Root Entity nodes in use: " << nodes_used << "/" << (nodes_used + nodes_free) << std::endl;
		}

		for(auto &ewl : write_listeners)
			delete ewl;
		if(print_listener != nullptr)
			delete print_listener;

		if(debug_internal_memory)
		{
		#ifndef AMALGAM_FAST_MEMORY_INTEGRITY
			//AMALGAM_FAST_MEMORY_INTEGRITY already calls VerifyEvaluableNodeIntegrity on entity destruction
			entity->VerifyEvaluableNodeIntegrityAndAllContainedEntities();
		#endif

			delete entity;

			auto num_strings_used = string_intern_pool.GetNumDynamicStringsInUse();
			//there should always at least be the empty string
			if(num_strings_used > 0)
			{
				std::cerr << "ERROR: Num strings still in use: " << num_strings_used << std::endl;
				std::vector<std::pair<std::string, size_t>> in_use = string_intern_pool.GetDynamicStringsInUse();
				for(auto &[s, count] : in_use)
					std::cerr << '"' << s << "\":" << count << std::endl;

				return_val = -1;
			}

			std::cout << "Memory reclamation complete." << std::endl;
		}

		return return_val;
	}

	return 0;
}
