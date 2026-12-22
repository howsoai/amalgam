//project headers:
#include "Interpreter.h"
#include "InterpreterApplySpecializations.h"
#include "InterpreterConcurrencyManager.h"
#include "OpcodeDetails.h"

static std::string _opcode_group = "Iteration and Container Transform";

static OpcodeInitializer _ENT_RANGE(ENT_RANGE, &Interpreter::InterpretNode_ENT_RANGE, []() {
	OpcodeDetails d;
	d.parameters = OpcodeDetails::ParameterSchema{
		OpcodeDetails::ParameterGroup({"function", OpcodeDetails::DataType::ANY_BASIC, true}),
		OpcodeDetails::ParameterGroup({"low_endpoint", OpcodeDetails::DataType::NUMBER}),
		OpcodeDetails::ParameterGroup({"high_endpoint", OpcodeDetails::DataType::NUMBER}),
		OpcodeDetails::ParameterGroup({"step_size", OpcodeDetails::DataType::NUMBER, true})
	};
	d.returns = OpcodeDetails::DataType::LIST;
	d.allowsConcurrency = true;
	d.description = R"(Evaluates to a list with the range from `low_endpoint` to `high_endpoint`.  The default `step_size` is 1.  Evaluates to an empty list if the range is not valid.  If four arguments are specified, then `function` will be evaluated for each value in the range.)";
	d.examples = MakeAmalgamExamples({
		{R"&((range 0 10))&", R"([
	0
	1
	2
	3
	4
	5
	6
	7
	8
	9
	10
])"},
			{R"&((range 10 0))&", R"([
	10
	9
	8
	7
	6
	5
	4
	3
	2
	1
	0
])"},
			{R"&((range 0 5 0))&", R"([])"},
			{R"&((range 0 5 1))&", R"([0 1 2 3 4 5])"},
			{R"&((range 12 0 5 1))&", R"([12 12 12 12 12 12])"},
			{R"&((range
	(lambda
		(+ (current_index) 1)
	)
	0
	5
	1
))&", R"([1 2 3 4 5 6])"},
			{R"&(||(range
	(lambda
		(+ (current_index) 1)
	)
	0
	5
	1
))&", R"([1 2 3 4 5 6])"}
		});
	d.newTargetScope = true;
	d.valueNewness = OpcodeDetails::OpcodeReturnNewnessType::CONDITIONAL;
	d.frequencyPer10000Opcodes = 4.5;
	d.opcodeGroup = _opcode_group;
	return d;
});

EvaluableNodeReference Interpreter::InterpretNode_ENT_RANGE(EvaluableNode *en, EvaluableNodeRequestedValueTypes immediate_result)
{
	auto &ocn = en->GetOrderedChildNodesReference();
	size_t num_params = ocn.size();

	if(num_params < 2) [[unlikely]]
		return EvaluableNodeReference::Null();

	//get the index of the start index based on how many parameters there are, if there is a function
	size_t index_of_start = (num_params < 4 ? 0 : 1);

	double range_start = InterpretNodeIntoNumberValue(ocn[index_of_start + 0]);
	double range_end = InterpretNodeIntoNumberValue(ocn[index_of_start + 1]);

	if(FastIsNaN(range_start) || FastIsNaN(range_end)) [[unlikely]]
		return EvaluableNodeReference::Null();

	//default step size
	double range_step_size = 1;
	if(range_end < range_start)
		range_step_size = -1;

	//if specified step size, get and make sure it's ok
	if(num_params > 2)
	{
		range_step_size = InterpretNodeIntoNumberValue(ocn[index_of_start + 2]);
		if(FastIsNaN(range_step_size)) [[unlikely]]
			return EvaluableNodeReference::Null();

		//if not a good size, return empty list
		if(!(range_start <= range_end && range_step_size > 0)
			&& !(range_end <= range_start && range_step_size < 0))
		{
			return EvaluableNodeReference(evaluableNodeManager->AllocNode(ENT_LIST), true);
		}
	}

	size_t num_nodes = static_cast<size_t>((range_end - range_start) / range_step_size) + 1;

	//make sure continuing would not use too much memory
	if(ConstrainedAllocatedNodes())
	{
		if(interpreterConstraints->WouldNewAllocatedNodesExceedConstraint(
			evaluableNodeManager->GetNumberOfUsedNodes() + num_nodes))
			return EvaluableNodeReference::Null();
	}

	//if no function, just return a list of numbers
	if(index_of_start == 0)
	{
		EvaluableNodeReference range_list(evaluableNodeManager->AllocNode(ENT_LIST), true);

		auto &range_list_ocn = range_list->GetOrderedChildNodesReference();
		range_list_ocn.resize(num_nodes);
		for(size_t i = 0; i < num_nodes; i++)
			range_list_ocn[i] = evaluableNodeManager->AllocNode(i * range_step_size + range_start);

		return range_list;
	}

	//if a function is specified, then set up appropriate data structures to call the function and move the indices for the index and value parameters
	EvaluableNodeReference function = InterpretNodeWithoutCopyingImmediates(ocn[0]);
	auto node_stack = CreateOpcodeStackStateSaver(function);

	if(immediate_result.NoValueRequested())
	{
	#ifdef MULTITHREAD_SUPPORT
		if(en->GetConcurrency() && num_nodes > 1)
		{
			InterpreterConcurrencyManagerConstructionStackWithoutResults concurrency_manager(this, num_nodes, function);

			for(size_t node_index = 0; node_index < num_nodes; node_index++)
				concurrency_manager.AddTask(
					EvaluableNodeImmediateValueWithType(node_index * range_step_size + range_start),
					nullptr);

			concurrency_manager.CompleteConcurrentExecution();
			return EvaluableNodeReference::Null();
		}
	#endif

		PushNewConstructionContext(_null_reference, _null_reference, EvaluableNodeImmediateValueWithType(0.0), nullptr);

		for(size_t i = 0; i < num_nodes; i++)
		{
			//pass index of list to be mapped -- leave value at nullptr
			SetTopCurrentIndexInConstructionStack(i * range_step_size + range_start);

			EvaluableNodeReference element_result = InterpretNodeForImmediateUse(function);
			evaluableNodeManager->FreeNodeTreeIfPossible(element_result);
		}

		PopConstructionContextAndGetExecutionSideEffectFlag();

		return EvaluableNodeReference::Null();
	}

#ifdef MULTITHREAD_SUPPORT
	if(en->GetConcurrency() && num_nodes > 1)
	{
		EvaluableNodeReference result(evaluableNodeManager->AllocNode(ENT_LIST), true);
		auto &result_ocn = result->GetOrderedChildNodesReference();
		result_ocn.resize(num_nodes);
		node_stack.PushEvaluableNode(result);
		//set as needing cycle check; concurrency_manager will clear it if it is not needed when finished
		result->SetNeedCycleCheck(true);

		InterpreterConcurrencyManagerConstructionStackWithResults
			concurrency_manager(this, num_nodes, nullptr, &result);

		for(size_t node_index = 0; node_index < num_nodes; node_index++)
			concurrency_manager.AddTask<EvaluableNode *>(function,
				EvaluableNodeImmediateValueWithType(node_index * range_step_size + range_start),
				nullptr, result_ocn[node_index]);

		concurrency_manager.CompleteConcurrentExecution();

		concurrency_manager.UpdateResultEvaluableNodePropertiesBasedOnNewChildNodes(result);
		return result;
	}
#endif

	//don't apply optimizations if there are no nodes; let calling opcodes handle those edge cases
	if(immediate_result.AnyComplexImmediateType() && num_nodes > 0)
	{
		auto [computed, retval] = AttemptSpecializedInterpret(immediate_result,
			[&](auto operation)
			{
			PushNewConstructionContext(_null_reference, _null_reference, EvaluableNodeImmediateValueWithType(0.0), nullptr);

				auto acc = operation.Init();

				for(size_t i = 0; i < num_nodes; ++i)
				{
					//pass index of list to be mapped -- leave value at nullptr
					SetTopCurrentIndexInConstructionStack(i * range_step_size + range_start);

					if(!operation.template Step<true>(*this, function, acc)) [[unlikely]]
					{
						PopConstructionContextAndGetExecutionSideEffectFlag();
						return EvaluableNodeReference::Null();
					}
				}

				PopConstructionContextAndGetExecutionSideEffectFlag();
				return operation.Finish(acc);
			});

		if(computed)
			return retval;
	}

	EvaluableNodeReference result(evaluableNodeManager->AllocNode(ENT_LIST), true);
	auto &result_ocn = result->GetOrderedChildNodesReference();
	result_ocn.resize(num_nodes);
	PushNewConstructionContext(nullptr, result, EvaluableNodeImmediateValueWithType(0.0), nullptr);

	for(size_t i = 0; i < num_nodes; i++)
	{
		//pass index of list to be mapped -- leave value at nullptr
		SetTopCurrentIndexInConstructionStack(i * range_step_size + range_start);

		EvaluableNodeReference element_result = InterpretNode(function);
		result_ocn[i] = element_result;
		result.UpdatePropertiesBasedOnAttachedNode(element_result);
	}

	PopConstructionContextAndGetExecutionSideEffectFlag();
	return result;
}

static OpcodeInitializer _ENT_REWRITE(ENT_REWRITE, &Interpreter::InterpretNode_ENT_REWRITE, []() {
	OpcodeDetails d;
	d.parameters = OpcodeDetails::ParameterSchema{
		OpcodeDetails::ParameterGroup({"function", OpcodeDetails::DataType::ANY_BASIC}),
		OpcodeDetails::ParameterGroup({"node", OpcodeDetails::DataType::ANY_BASIC})
	};
	d.returns = OpcodeDetails::DataType::ANY_BASIC;
	d.description = R"(Rewrites `target` by applying the `function` in a bottom-up manner.  For each node in the `node` structure, it pushes a new target scope onto the target stack, with `(current_value)` being the current node and `(current_index)` being to the index to the current node relative to the node passed into rewrite accessed via target, and evaluates `function`.  Returns the resulting structure, after have been rewritten by function.  Note that there is a small performance overhead if `target` is a graph structure rather than a tree structure.)";
	d.examples = MakeAmalgamExamples({
		{R"&((rewrite
	(lambda
		(if
			(~ (current_value) 0)
			(+ (current_value) 1)
			(current_value)
		)
	)
	[
		(associate "a" 13)
	]
))&", R"([
	{a 14}
])"},
			{R"&(;rewrite all integer additions into multiplies and then fold constants
(rewrite
	(lambda
		
		;find any nodes with a + and where its list is filled to its size with integers
		(if
			(and
				(=
					(get_type (current_value))
					(lambda (+))
				)
				(=
					(size (current_value))
					(size
						(filter
							(lambda
								(~ (current_value) 0)
							)
							(current_value)
						)
					)
				)
			)
			(reduce
				(lambda
					(* (previous_result) (current_value))
				)
				(current_value)
			)
			(current_value)
		)
	)
	
	;original code with additions to be rewritten
	(lambda
		[
			(associate
				"a"
				(+
					3
					(+ 13 4 2)
				)
			)
		]
	)
))&", R"([
	(associate "a" 312)
])"},
			{R"&(;rewrite numbers as sums of position in the list and the number (all 8s)
(rewrite
	(lambda
		
		;find any nodes with a + and where its list is filled to its size with integers
		(if
			(=
				(get_type_string (current_value))
				"number"
			)
			(+
				(current_value)
				(get_value (current_index))
			)
			(current_value)
		)
	)
	
	;original code with additions to be rewritten
	(lambda
		[
			8
			7
			6
			5
			4
			3
			2
			1
			0
		]
	)
))&", R"([
	8
	8
	8
	8
	8
	8
	8
	8
	8
])"},
			{R"&((rewrite
	(lambda
		(if
			(and
				(=
					(get_type (current_value))
					(lambda (+))
				)
				(=
					(size (current_value))
					(size
						(filter
							(lambda
								(~ (current_value) 0)
							)
							(current_value)
						)
					)
				)
			)
			(reduce
				(lambda
					(+ (previous_result) (current_value))
				)
				(current_value)
			)
			(current_value)
		)
	)
	(lambda
		(+
			(+ 13 4)
			a
		)
	)
))&", R"((+ 17 a))"}
		});
	d.newTargetScope = true;
	d.valueNewness = OpcodeDetails::OpcodeReturnNewnessType::EXISTING;
	d.frequencyPer10000Opcodes = 1.0;
	d.opcodeGroup = _opcode_group;
	return d;
});

EvaluableNodeReference Interpreter::InterpretNode_ENT_REWRITE(EvaluableNode *en, EvaluableNodeRequestedValueTypes immediate_result)
{
	auto &ocn = en->GetOrderedChildNodesReference();
	if(ocn.size() < 2) [[unlikely]]
		return EvaluableNodeReference::Null();

	auto function = InterpretNodeWithoutCopyingImmediates(ocn[0]);
	if(EvaluableNode::IsNull(function)) [[unlikely]]
		return EvaluableNodeReference::Null();
	auto node_stack = CreateOpcodeStackStateSaver(function);

	//get tree and make a copy so it can be modified in-place
	auto to_modify = InterpretNode(ocn[1]);

	FastHashMap<EvaluableNode *, EvaluableNode *> original_node_to_new_node;
	PushNewConstructionContext(_null_reference, _null_reference, EvaluableNodeImmediateValueWithType(), to_modify);
	EvaluableNodeReference result = RewriteByFunction(function, to_modify, original_node_to_new_node);
	PopConstructionContextAndGetExecutionSideEffectFlag();

	//there's a chance many of the nodes marked as being not cycle free actually are
	EvaluableNodeManager::UpdateFlagsForNodeTree(result);

	return result;
}

static OpcodeInitializer _ENT_MAP(ENT_MAP, &Interpreter::InterpretNode_ENT_MAP, []() {
	OpcodeDetails d;
	d.parameters = OpcodeDetails::ParameterSchema{
		OpcodeDetails::ParameterGroup({"function", OpcodeDetails::DataType::ANY_BASIC}),
		OpcodeDetails::ParameterGroup({"collection", OpcodeDetails::DataType::LIST | OpcodeDetails::DataType::ASSOC, true}, true)
	};
	d.returns = OpcodeDetails::DataType::LIST | OpcodeDetails::DataType::ASSOC;
	d.allowsConcurrency = true;
	d.description = R"(For each element in the collection, pushes a new target scope onto the stack, so that `(current_value)` accesses the element or elements in the list and `(current_index)` accesses the list or assoc index, with `(target)` representing the outer set of lists or assocs, and evaluates the function.  Returns the list of results, mapping the list via the specified `function`.  If multiple lists or assocs are specified, then it pulls from each list or assoc simultaneously (null if overrun or index does not exist) and `(current_value)` contains an array of the values in parameter order.  Note that concurrency is only available when more than one one collection is specified.)";
	d.examples = MakeAmalgamExamples({
					{R"&((map
	(lambda
		(* (current_value) 2)
	)
	[1 2 3 4]
))&", R"([2 4 6 8])"},
			{R"&((map
	(lambda
		(+ (current_value) (current_index))
	)
	[
		10
		1
		20
		2
		30
		3
		40
		4
	]
))&", R"([
	10
	2
	22
	5
	34
	8
	46
	11
])"},
			{R"&((map
	(lambda
		(+ (current_value) (current_index))
	)
	(associate
		10
		1
		20
		2
		30
		3
		40
		4
	)
))&", R"({
	10 11
	20 22
	30 33
	40 44
})"},
			{R"&((map
	(lambda
		(+
			(get (current_value) 0)
			(get (current_value) 1)
		)
	)
	[1 2 3 4 5 6]
	[2 2 2 2 2 2]
))&", R"([3 4 5 6 7 8])"},
			{R"&((map
	(lambda
		(+
			(get (current_value) 0)
			(get (current_value) 1)
		)
	)
	[1 2 3 4 5]
	[2 2 2 2 2 2]
))&", R"([3 4 5 6 7 .null])"},
			{R"&((map
	(lambda
		(+
			(get (current_value) 0)
			(get (current_value) 1)
			(get (current_value) 2)
		)
	)
	(associate 0 0 1 1 "a" 3)
	(associate 0 1 "a" 4)
	[2 2 2 2]
))&", R"({
	0 3
	1 .null
	2 .null
	3 .null
	a .null
})"}
		});
	d.newTargetScope = true;
	d.valueNewness = OpcodeDetails::OpcodeReturnNewnessType::PARTIAL;
	d.frequencyPer10000Opcodes = 39.0;
	d.opcodeGroup = _opcode_group;
	return d;
});

EvaluableNodeReference Interpreter::InterpretNode_ENT_MAP(EvaluableNode *en, EvaluableNodeRequestedValueTypes immediate_result)
{
	auto &ocn = en->GetOrderedChildNodesReference();
	if(ocn.size() < 2) [[unlikely]]
		return EvaluableNodeReference::Null();

	auto function = InterpretNodeWithoutCopyingImmediates(ocn[0]);
	auto node_stack = CreateOpcodeStackStateSaver(function);

	EvaluableNodeReference result = EvaluableNodeReference::Null();

	if(ocn.size() == 2)
	{
		//get list
		auto list = InterpretNode(ocn[1]);
		if(list == nullptr) [[unlikely]]
			return EvaluableNodeReference::Null();

		if(list->IsOrderedArray())
		{
			auto &list_ocn = list->GetOrderedChildNodesReference();
			size_t num_nodes = list_ocn.size();

		#ifdef MULTITHREAD_SUPPORT
			if(en->GetConcurrency() && num_nodes > 1)
			{
				node_stack.PushEvaluableNode(list);

				if(immediate_result.NoValueRequested())
				{
					InterpreterConcurrencyManagerConstructionStackWithoutResults
						concurrency_manager(this, num_nodes, function);

					for(size_t node_index = 0; node_index < num_nodes; node_index++)
						concurrency_manager.AddTask(
							EvaluableNodeImmediateValueWithType(static_cast<double>(node_index)), list_ocn[node_index]);

					concurrency_manager.CompleteConcurrentExecution();

					return EvaluableNodeReference::Null();
				}
				else //not immediate
				{
					InterpreterConcurrencyManagerConstructionStackWithResults concurrency_manager(this, num_nodes, list, &result);

					//create result_list as a copy of the current list, but without child nodes
					result = EvaluableNodeReference(evaluableNodeManager->AllocNode(list->GetType()), true);
					auto &result_ocn = result->GetOrderedChildNodesReference();
					result_ocn.resize(num_nodes);
					//set as needing cycle check; concurrency_manager will clear it if it is not needed when finished
					result->SetNeedCycleCheck(true);
					node_stack.PushEvaluableNode(result);

					for(size_t node_index = 0; node_index < num_nodes; node_index++)
						concurrency_manager.AddTask<EvaluableNode *>(function,
							EvaluableNodeImmediateValueWithType(static_cast<double>(node_index)),
							list_ocn[node_index], result_ocn[node_index]);

					concurrency_manager.CompleteConcurrentExecution();

					concurrency_manager.UpdateResultEvaluableNodePropertiesBasedOnNewChildNodes(result);
					if(result.unique && !concurrency_manager.HadSideEffects())
						evaluableNodeManager->FreeNodeTreeIfPossible(list);

					return result;
				}
			}
		#endif

			//don't apply optimizations if there are no nodes; let calling opcodes handle those edge cases
			if(immediate_result.AnyComplexImmediateType() && num_nodes > 0)
			{
				auto [computed, retval] = AttemptSpecializedInterpret(immediate_result,
					[&](auto operation)
					{
						PushNewConstructionContext(list, _null_reference, EvaluableNodeImmediateValueWithType(0.0), nullptr);

						auto acc = operation.Init();

						auto &list_ocn = list->GetOrderedChildNodesReference();
						size_t num_nodes = list_ocn.size();
						for(size_t i = 0; i < num_nodes; ++i)
						{
							SetTopCurrentIndexInConstructionStack(static_cast<double>(i));
							SetTopCurrentValueInConstructionStack(list_ocn[i]);

							if(!operation.template Step<true>(*this, function, acc)) [[unlikely]]
							{
								PopConstructionContextAndGetExecutionSideEffectFlag();
								return EvaluableNodeReference::Null();
							}
						}

						if(!PopConstructionContextAndGetExecutionSideEffectFlag())
							evaluableNodeManager->FreeNodeTreeIfPossible(list);

						return operation.Finish(acc);
					});

				if(computed)
					return retval;
			}

			//create result_list as a copy of the current list, but without child nodes
			result = EvaluableNodeReference(evaluableNodeManager->AllocNode(list->GetType()), true);
			auto &result_ocn = result->GetOrderedChildNodesReference();
			result_ocn.resize(num_nodes);

			PushNewConstructionContext(list, result, EvaluableNodeImmediateValueWithType(0.0), nullptr);

			for(size_t i = 0; i < num_nodes; i++)
			{
				//pass value of list to be mapped
				SetTopCurrentIndexInConstructionStack(static_cast<double>(i));
				SetTopCurrentValueInConstructionStack(list_ocn[i]);

				EvaluableNodeReference element_result = InterpretNode(function);
				result_ocn[i] = element_result;
				result.UpdatePropertiesBasedOnAttachedNode(element_result);
			}

			if(PopConstructionContextAndGetExecutionSideEffectFlag())
			{
				//can at least free the top node
				evaluableNodeManager->FreeNodeIfPossible(list);
			}
			else
			{
				if(result.unique)
					evaluableNodeManager->FreeNodeTreeIfPossible(list);
				else
					evaluableNodeManager->FreeNodeIfPossible(list);
			}

			return result;
		}
		else if(list->IsAssociativeArray())
		{
			auto list_mcn = list->GetMappedChildNodesViewOnAssoc();
			size_t num_nodes = list_mcn.size();

		#ifdef MULTITHREAD_SUPPORT
			if(en->GetConcurrency() && num_nodes > 1)
			{
				node_stack.PushEvaluableNode(list);

				if(immediate_result.NoValueRequested())
				{
					InterpreterConcurrencyManagerConstructionStackWithoutResults
						concurrency_manager(this, num_nodes, function);

					for(auto &[list_id, list_node] : list_mcn)
						concurrency_manager.AddTask(
							EvaluableNodeImmediateValueWithType(list_id), list_node);

					concurrency_manager.CompleteConcurrentExecution();

					return EvaluableNodeReference::Null();
				}
				else //not immediate
				{
					InterpreterConcurrencyManagerConstructionStackWithResults
						concurrency_manager(this, num_nodes, list, &result);

					//create result_list as a copy of the current list, but without child nodes
					result = EvaluableNodeReference(evaluableNodeManager->AllocNode(list->GetType()), true);
					//populate result_mcn with all a slot for each child node,
					//as do not want to change this allocation during potential concurrent execution
					//and because iterators may be invalidated when the map is changed
					auto result_mcn = result->GetMappedChildNodesViewOnAssoc();
					result_mcn.reserve(num_nodes);
					for(auto &[sid, cn] : list_mcn)
						result_mcn.emplace(string_intern_pool.CreateStringReference(sid), nullptr);
					node_stack.PushEvaluableNode(result);
					//set as needing cycle check; concurrency_manager will clear it if it is not needed when finished
					result->SetNeedCycleCheck(true);

					for(auto &[result_id, result_node] : result_mcn)
					{
						//get the original data element
						auto list_node_entry = list_mcn.find(result_id);
						EvaluableNode *list_node = nullptr;
						if(list_node_entry != end(list_mcn))
							list_node = list_node_entry->second;

						concurrency_manager.AddTask<EvaluableNode *>(function,
							EvaluableNodeImmediateValueWithType(result_id), list_node, result_node);
					}

					concurrency_manager.CompleteConcurrentExecution();

					concurrency_manager.UpdateResultEvaluableNodePropertiesBasedOnNewChildNodes(result);
					if(result.unique && !concurrency_manager.HadSideEffects())
						evaluableNodeManager->FreeNodeTreeIfPossible(list);

					return result;
				}
			}
		#endif

			//don't apply optimizations if there are no nodes; let calling opcodes handle those edge cases
			if(immediate_result.AnyComplexImmediateType() && num_nodes > 0)
			{
				auto [computed, retval] = AttemptSpecializedInterpret(immediate_result,
					[&](auto operation)
					{
						PushNewConstructionContext(list, _null_reference,
							EvaluableNodeImmediateValueWithType(string_intern_pool.NOT_A_STRING_ID), nullptr);

						auto acc = operation.Init();

						auto map_mcn = list->GetMappedChildNodesViewOnAssoc();
						for(auto &[map_id, map_node] : map_mcn)
						{
							SetTopCurrentIndexInConstructionStack(map_id);
							SetTopCurrentValueInConstructionStack(map_node);

							if(!operation.template Step<true>(*this, function, acc)) [[unlikely]]
							{
								PopConstructionContextAndGetExecutionSideEffectFlag();
								return EvaluableNodeReference::Null();
							}
						}

						if(!PopConstructionContextAndGetExecutionSideEffectFlag())
							evaluableNodeManager->FreeNodeTreeIfPossible(list);

						return operation.Finish(acc);
					});

				if(computed)
					return retval;
			}

			//create result_list as a copy of the current list, but without child nodes
			result = EvaluableNodeReference(evaluableNodeManager->AllocNode(list->GetType()), true);
			//populate result_mcn with all a slot for each child node,
			//as do not want to change this allocation during potential concurrent execution
			//and because iterators may be invalidated when the map is changed
			auto result_mcn = result->GetMappedChildNodesViewOnAssoc();
			result_mcn.reserve(num_nodes);
			for(auto &[sid, cn] : list_mcn)
				result_mcn.emplace(string_intern_pool.CreateStringReference(sid), nullptr);
			node_stack.PushEvaluableNode(result);
			//set as needing cycle check; concurrency_manager will clear it if it is not needed when finished
			result->SetNeedCycleCheck(true);

			PushNewConstructionContext(list, result, EvaluableNodeImmediateValueWithType(StringInternPool::NOT_A_STRING_ID), nullptr);

			for(auto &[result_id, result_node] : result_mcn)
			{
				SetTopCurrentIndexInConstructionStack(result_id);

				//get the original data element
				auto list_node_entry = list_mcn.find(result_id);
				if(list_node_entry != end(list_mcn))
					SetTopCurrentValueInConstructionStack(list_node_entry->second);

				//keep the original type of element_result instead of directly assigning
				//in order to keep the node properties to be updated below
				EvaluableNodeReference element_result = InterpretNode(function);
				result_node = element_result;
				result.UpdatePropertiesBasedOnAttachedNode(element_result);
			}

			if(PopConstructionContextAndGetExecutionSideEffectFlag())
			{
				//can at least free the top node
				evaluableNodeManager->FreeNodeIfPossible(list);
			}
			else
			{
				if(result.unique)
					evaluableNodeManager->FreeNodeTreeIfPossible(list);
				else
					evaluableNodeManager->FreeNodeIfPossible(list);
			}

			return result;
		}
	}
	else //multiple inputs
	{
		EvaluableNodeReference inputs_list_node(evaluableNodeManager->AllocNode(ENT_LIST), true);
		//set to need cycle check because don't know what will be attached
		inputs_list_node->SetOrderedChildNodesSize(ocn.size() - 1);
		auto &inputs = inputs_list_node->GetOrderedChildNodesReference();

		//track references separately so they can be freed accordingly
		std::vector<EvaluableNodeReference> input_references;
		input_references.resize(ocn.size() - 1);

		//process inputs, get size and whether needs to be associative array
		bool need_assoc = false;

		//note that unique_keys will maintain references to each StringID that must be freed
		//needed if any of the containers is an ENT_ASSOC
		FastHashSet<StringInternPool::StringID> unique_keys;
		//keep a list to maintain order
		std::vector<StringInternPool::StringID> unique_keys_list;
		size_t largest_size = 0; //only if have list

		node_stack.PushEvaluableNode(inputs_list_node);
		for(size_t i = 0; i < ocn.size() - 1; i++)
		{
			EvaluableNodeReference cur_input = InterpretNode(ocn[i + 1]);
			input_references[i] = cur_input;
			inputs_list_node.UpdatePropertiesBasedOnAttachedNode(cur_input);
			inputs[i] = cur_input;

			if(EvaluableNode::IsNull(cur_input) || cur_input->IsTerminal())
				continue;

			if(cur_input->IsAssociativeArray())
			{
				need_assoc = true;
				for(auto &n_id : cur_input->GetMappedChildNodesViewOnAssoc() | std::views::keys)
				{
					auto [inserted_node, inserted] = unique_keys.insert(n_id);
					//if it was inserted, then need to keep track of the string reference
					if(inserted)
					{
						unique_keys_list.emplace_back(n_id);
						string_intern_pool.CreateStringReference(n_id);
					}
				}
			}
			else //ordered
			{
				largest_size = std::max(largest_size, cur_input->GetOrderedChildNodesReference().size());
			}
		}
		node_stack.PopEvaluableNode();

		//execute over groups of nodes
		bool any_side_effects = false;
		bool result_was_originally_unique = true;
		if(!need_assoc)
		{
			result = EvaluableNodeReference(evaluableNodeManager->AllocNode(ENT_LIST), true);
			result->GetOrderedChildNodesReference().resize(largest_size);

			PushNewConstructionContext(inputs_list_node, result, EvaluableNodeImmediateValueWithType(0.0), nullptr);

			for(size_t index = 0; index < largest_size; index++)
			{
				//set index value
				SetTopCurrentIndexInConstructionStack(static_cast<double>(index));

				//combine input slices together into value
				EvaluableNode *input_slice = evaluableNodeManager->AllocNode(ENT_LIST);
				auto &is_ocn = input_slice->GetOrderedChildNodesReference();
				is_ocn.resize(inputs.size());
				for(size_t i = 0; i < inputs.size(); i++)
				{
					if(inputs[i] == nullptr || index >= inputs[i]->GetOrderedChildNodes().size())
					{
						is_ocn[i] = nullptr;
						continue;
					}
					is_ocn[i] = inputs[i]->GetOrderedChildNodes()[index];
				}
				SetTopCurrentValueInConstructionStack(input_slice);

				EvaluableNodeReference element_result = InterpretNode(function);
				result->GetOrderedChildNodesReference()[index] = element_result;
				result.UpdatePropertiesBasedOnAttachedNode(element_result);
			}

			result_was_originally_unique = result.unique;
			if(PopConstructionContextAndGetExecutionSideEffectFlag())
			{
				any_side_effects = true;
				result.unique = false;
				result.uniqueUnreferencedTopNode = false;
			}
		}
		else //need associative array
		{
			result = EvaluableNodeReference(evaluableNodeManager->AllocNode(ENT_ASSOC), true);
			result->ReserveMappedChildNodes(largest_size + unique_keys_list.size());

			PushNewConstructionContext(inputs_list_node, result, EvaluableNodeImmediateValueWithType(0.0), nullptr);

			//do any numbers from lists first
			for(size_t index = 0; index < largest_size; index++)
			{
				//set index value
				SetTopCurrentIndexInConstructionStack(static_cast<double>(index));

				//combine input slices together into value
				EvaluableNode *input_slice = evaluableNodeManager->AllocNode(ENT_LIST);
				auto &is_ocn = input_slice->GetOrderedChildNodesReference();
				is_ocn.resize(inputs.size());
				for(size_t i = 0; i < inputs.size(); i++)
				{
					if(inputs[i] == nullptr)
					{
						is_ocn[i] = nullptr;
					}
					else if(inputs[i]->IsAssociativeArray())
					{
						const std::string index_string = EvaluableNode::NumberToString(index, true);
						EvaluableNode **found = inputs[i]->GetMappedChildNode(index_string);
						if(found != nullptr)
							is_ocn[i] = *found;
					}
					else //list
					{
						if(index < inputs[i]->GetOrderedChildNodes().size())
							is_ocn[i] = inputs[i]->GetOrderedChildNodes()[index];
					}
				}
				SetTopCurrentValueInConstructionStack(input_slice);

				EvaluableNodeReference element_result = InterpretNode(function);
				std::string index_string = EvaluableNode::NumberToString(index, true);
				result->SetMappedChildNode(index_string, element_result);
				result.UpdatePropertiesBasedOnAttachedNode(element_result);

				//remove from keys so it isn't clobbered when checking assoc keys
				StringInternPool::StringID index_sid = string_intern_pool.GetIDFromString(index_string);
				if(unique_keys.erase(index_sid))
					string_intern_pool.DestroyStringReference(index_sid);
			}

			//now perform for all assocs
			for(auto &index_sid : unique_keys_list)
			{
				//skip over any keys already accounted for
				if(!unique_keys.count(index_sid))
					continue;

				//set index value
				SetTopCurrentIndexInConstructionStack(index_sid);

				//combine input slices together into value
				EvaluableNode *input_slice = evaluableNodeManager->AllocNode(ENT_LIST);
				auto &is_ocn = input_slice->GetOrderedChildNodesReference();
				is_ocn.resize(inputs.size());
				for(size_t i = 0; i < inputs.size(); i++)
				{
					//dealt with lists previously, only assoc in this pass
					if(!EvaluableNode::IsAssociativeArray(inputs[i]))
						is_ocn[i] = nullptr;
					else
					{
						EvaluableNode **found = inputs[i]->GetMappedChildNode(index_sid);
						if(found != nullptr)
							is_ocn[i] = *found;
					}
				}
				SetTopCurrentValueInConstructionStack(input_slice);

				EvaluableNodeReference element_result = InterpretNode(function);
				result->SetMappedChildNode(index_sid, element_result);
				result.UpdatePropertiesBasedOnAttachedNode(element_result);
			}

			result_was_originally_unique = result.unique;
			if(PopConstructionContextAndGetExecutionSideEffectFlag())
			{
				any_side_effects = true;
				result.unique = false;
				result.uniqueUnreferencedTopNode = false;
			}

		} //needed to process as assoc array

		//free all references still left
		string_intern_pool.DestroyStringReferences(unique_keys);

		if(any_side_effects)
		{
			//can at least free the top node
			evaluableNodeManager->FreeNodeIfPossible(inputs_list_node);
		}
		else //no side effects
		{
			evaluableNodeManager->FreeNodeIfPossible(inputs_list_node);
			if(result_was_originally_unique)
			{	
				for(auto &ref : input_references)
					evaluableNodeManager->FreeNodeTreeIfPossible(ref);
			}
		}

		return result;
	}

	//shouldn't make it here, but compiler complained
	return result;
}

static OpcodeInitializer _ENT_FILTER(ENT_FILTER, &Interpreter::InterpretNode_ENT_FILTER, []() {
	OpcodeDetails d;
	d.parameters = OpcodeDetails::ParameterSchema(OpcodeDetails::ChildNodeStructureType::ORDERED,
	{
		OpcodeDetails::ParameterGroup({"function", OpcodeDetails::DataType::ANY_BASIC, true}),
		OpcodeDetails::ParameterGroup({"collection", OpcodeDetails::DataType::LIST | OpcodeDetails::DataType::ASSOC}),
		OpcodeDetails::ParameterGroup({"match_on_value", OpcodeDetails::DataType::BOOL, true})
	});
	d.returns = OpcodeDetails::DataType::LIST | OpcodeDetails::DataType::ASSOC;
	d.allowsConcurrency = true;
	d.description = R"(For each element in the `collection`, pushes a new target scope onto the stack, so that `(current_value)` accesses the element in the list and `(current_index)` accesses the list or assoc index, with `(target)` representing the original list or assoc, and evaluates the function.  If `function` evaluates to true, then the element is put in a new list or assoc (matching the input type) that is returned.  If function is omitted, then it will remove any elements in the collection that are null.  The parameter match_on_value defaults to null, which will evaluate the function.  However, if match_on_value is true, it will only retain elements which equal the value in function and if match_on_value is false, it will retain elements which do not equal the value in function.  Using match_on_value and wrapping filter in a size opcode additionally acts as an efficient way to count the number of a specific element in a container.)";
	d.examples = MakeAmalgamExamples({
		{R"&((filter
	(lambda
		(> (current_value) 2)
	)
	[1 2 3 4]
))&", R"([3 4])"},
			{R"&((filter
	(lambda
		(< (current_index) 3)
	)
	[
		10
		1
		20
		2
		30
		3
		40
		4
	]
))&", R"([10 1 20])"},
			{R"&((filter
	(lambda
		(< (current_index) 20)
	)
	(associate
		10
		1
		20
		2
		30
		3
		40
		4
	)
))&", R"({10 1})"},
			{R"&((filter
	[
		10
		1
		20
		.null
		30
		.null
		.null
		40
		4
	]
))&", R"([10 1 20 30 40 4])"},
			{R"&((filter
	[
		10
		1
		20
		.null
		30
		""
		40
		4
	]
))&", R"([
	10
	1
	20
	30
	""
	40
	4
])"},
			{R"&((filter
	{
		a 10
		b 1
		c 20
		d ""
		e 30
		f 3
		g .null
		h 4
	}
))&", R"({
	a 10
	b 1
	c 20
	d ""
	e 30
	f 3
	h 4
})"},
			{R"&((filter
	{
		a 10
		b 1
		c 20
		d ""
		e 30
		f 3
		g .null
		h 4
	}
))&", R"({
	a 10
	b 1
	c 20
	d ""
	e 30
	f 3
	h 4
})"},
{ R"&((filter .null [.null 1 .null 2 .null 3] .false))&", R"([1 2 3])" },
{ R"&((filter .null {a .null b 1 c .null d 2 e .null f 3} .true))&", R"({a .null c .null e .null})" }
		});
	d.newTargetScope = true;
	d.valueNewness = OpcodeDetails::OpcodeReturnNewnessType::PARTIAL;
	d.frequencyPer10000Opcodes = 15.5;
	d.opcodeGroup = _opcode_group;
	return d;
});

EvaluableNodeReference Interpreter::InterpretNode_ENT_FILTER(EvaluableNode *en, EvaluableNodeRequestedValueTypes immediate_result)
{
	auto &ocn = en->GetOrderedChildNodesReference();
	if(ocn.size() == 0) [[unlikely]]
		return EvaluableNodeReference::Null();

	EvaluableNodeReference function = EvaluableNodeReference::Null();
	auto node_stack = CreateOpcodeStackStateSaver();

	bool match_on_value = false;
	bool match_on_not_value = false;
	size_t list_index = 0;
	if(ocn.size() == 1)
	{
		//match on not null
		match_on_not_value = true;
	}
	else //ocn.size() > 1
	{
		list_index = 1;
		function = InterpretNodeWithoutCopyingImmediates(ocn[0]);
		node_stack.PushEvaluableNode(function);

		if(ocn.size() > 2)
		{
			auto match_on_value_param = InterpretNodeForImmediateUse(ocn[2],
				EvaluableNodeRequestedValueTypes::Type::BOOL_OR_NULL);
			auto &match_on_value_ref = match_on_value_param.GetValue();

			if(!match_on_value_ref.IsNull())
			{
				if(match_on_value_ref.GetValueAsBoolean())
					match_on_value = true;
				else
					match_on_not_value = true;
			}
			evaluableNodeManager->FreeNodeTreeIfPossible(match_on_value_param);
		}
	}

	if(match_on_value || match_on_not_value)
	{
		if(immediate_result.AnyComplexImmediateType())
		{
			auto [computed, retval] = AttemptSpecializedInterpret(immediate_result,
					[&](auto operation)
					{
						auto list = InterpretNodeForImmediateUse(ocn[list_index]);
						if(EvaluableNode::IsNull(list))
							return EvaluableNodeReference::Null();

						auto acc = operation.Init();

						if(list->IsAssociativeArray())
						{
							auto list_mcn = list->GetMappedChildNodesViewOnAssoc();
							for(auto &[cn_id, cn] : list_mcn)
							{
								//want either to be equal or match_on_not_value, but not both or neither
								if(EvaluableNode::AreDeepEqual(cn, function) != match_on_not_value)
									operation.template Step<false>(*this, cn, acc);
							}
						}
						else if(list->IsOrderedArray())
						{
							auto &list_ocn = list->GetOrderedChildNodesReference();
							for(auto &cn : list_ocn)
							{
								if(EvaluableNode::AreDeepEqual(cn, function) != match_on_not_value)
									operation.template Step<false>(*this, cn, acc);
							}
						}

						evaluableNodeManager->FreeNodeTreeIfPossible(list);
						return operation.Finish(acc);
					});

			if(computed)
				return retval;
		}

		auto list = InterpretNode(ocn[list_index]);
		if(EvaluableNode::IsNull(list)) [[unlikely]]
			return EvaluableNodeReference::Null();

		if(list->IsAssociativeArray())
		{
			EvaluableNodeReference result_list(evaluableNodeManager->AllocNode(list->GetType()), list.unique, true);
			result_list->CopyMetadataFrom(list);
			EvaluableNode::SmallAssocType result_mcn;
			auto list_mcn = list->GetMappedChildNodesViewOnAssoc();

			bool free_unkept_nodes = (list.unique && !list->GetNeedCycleCheck());
			//for any nodes to be erased, FreeNodeTree and erase the index
			for(auto &[key, value] : list_mcn)
			{
				if(EvaluableNode::AreDeepEqual(value, function) != match_on_not_value)
					result_mcn.EmplaceUnique(key, value);
				else if(free_unkept_nodes)
					evaluableNodeManager->FreeNodeTree(value);
			}

			//move the result into the node
			auto result_mcn_view = result_list->GetMappedChildNodesViewOnAssoc();
			string_intern_pool.CreateStringReferences(result_mcn, [](auto n) { return n.first; });
			result_mcn_view = std::move(result_mcn);
			result_list->UpdateAllFlagsBasedOnNoReferencingChildNodes();
			if(list->GetNeedCycleCheck())
				result_list->SetNeedCycleCheck(true);

			evaluableNodeManager->FreeNodeIfPossible(list);

			return result_list;
		}
		else if(list->IsOrderedArray())
		{
			EvaluableNodeReference result_list(evaluableNodeManager->AllocNode(list->GetType()), list.unique, true);
			result_list->CopyMetadataFrom(list);
			auto &result_list_ocn = result_list->GetOrderedChildNodesReference();
			auto &list_ocn = list->GetOrderedChildNodesReference();

			bool free_unkept_nodes = (list.unique && !list->GetNeedCycleCheck());

			for(size_t i = 0; i < list_ocn.size(); i++)
			{
				if(EvaluableNode::AreDeepEqual(list_ocn[i], function) != match_on_not_value)
					result_list_ocn.push_back(list_ocn[i]);
				else if(free_unkept_nodes)
					evaluableNodeManager->FreeNodeTree(list_ocn[i]);
			}

			result_list->UpdateAllFlagsBasedOnNoReferencingChildNodes();
			if(list->GetNeedCycleCheck())
				result_list->SetNeedCycleCheck(true);

			evaluableNodeManager->FreeNodeIfPossible(list);

			return result_list;
		}

		return list;
	}

	//get list
	auto list = InterpretNode(ocn[list_index]);
	//if null, just return a new null, since it has no child nodes
	if(EvaluableNode::IsNull(list) || list->IsTerminal()) [[unlikely]]
	{
		evaluableNodeManager->FreeNodeTreeIfPossible(list);
		return EvaluableNodeReference::Null();
	}

	//create result_list as a copy of the current list, but without child nodes
	EvaluableNodeReference result_list(evaluableNodeManager->AllocNode(list->GetType()),
		list.unique, true);
	result_list->CopyMetadataFrom(list);
	result_list->SetNeedCycleCheck(list->GetNeedCycleCheck());
	result_list->SetIsIdempotent(list->GetIsIdempotent());
	bool had_side_effects = false;

	if(EvaluableNode::IsNull(function))
		return result_list;

	if(list->IsOrderedArray())
	{
		auto &list_ocn = list->GetOrderedChildNodesReference();
		auto &result_ocn = result_list->GetOrderedChildNodesReference();

	#ifdef MULTITHREAD_SUPPORT
		size_t num_nodes = list_ocn.size();
		if(en->GetConcurrency() && num_nodes > 1)
		{
			node_stack.PushEvaluableNode(list);
			node_stack.PushEvaluableNode(result_list);
			//set as needing cycle check; concurrency_manager will clear it if it is not needed when finished
			result_list->SetNeedCycleCheck(true);

			std::vector<EvaluableNodeReference> evaluations(num_nodes);

			InterpreterConcurrencyManagerConstructionStackWithResults
				concurrency_manager(this, num_nodes, list, &result_list);

			for(size_t node_index = 0; node_index < num_nodes; node_index++)
				concurrency_manager.AddTask<EvaluableNodeReference>(function,
					EvaluableNodeImmediateValueWithType(static_cast<double>(node_index)),
					list_ocn[node_index], evaluations[node_index]);

			concurrency_manager.CompleteConcurrentExecution();

			concurrency_manager.UpdateResultEvaluableNodePropertiesBasedOnNewChildNodes(result_list);
			had_side_effects = concurrency_manager.HadSideEffects();

			//filter by those child nodes that are true
			for(size_t i = 0; i < num_nodes; i++)
			{
				if(EvaluableNode::ToBool(evaluations[i]))
					result_ocn.push_back(list_ocn[i]);

				//only free nodes if the result is still unique, and it won't be if it was accessed
				if(!had_side_effects)
					evaluableNodeManager->FreeNodeTreeIfPossible(evaluations[i]);
			}

			evaluableNodeManager->FreeNodeIfPossible(list);
			return result_list;
		}
	#endif

		if(immediate_result.AnyComplexImmediateType())
		{
			auto [computed, retval] = AttemptSpecializedInterpret(immediate_result,
					[&](auto operation)
					{
						PushNewConstructionContext(list, result_list, EvaluableNodeImmediateValueWithType(0.0), nullptr);

						auto acc = operation.Init();

						//iterate over all child nodes
						for(size_t i = 0; i < list_ocn.size(); i++)
						{
							EvaluableNode *cur_value = list_ocn[i];

							SetTopCurrentIndexInConstructionStack(static_cast<double>(i));
							SetTopCurrentValueInConstructionStack(cur_value);

							//check current element
							if(InterpretNodeIntoBoolValue(function))
								operation.template Step<false>(*this, cur_value, acc);
						}

						if(!PopConstructionContextAndGetExecutionSideEffectFlag())
							evaluableNodeManager->FreeNodeTreeIfPossible(list);

						return operation.Finish(acc);
					});

			if(computed)
				return retval;
		}

		PushNewConstructionContext(list, result_list, EvaluableNodeImmediateValueWithType(0.0), nullptr);

		//iterate over all child nodes
		for(size_t i = 0; i < list_ocn.size(); i++)
		{
			EvaluableNode *cur_value = list_ocn[i];

			SetTopCurrentIndexInConstructionStack(static_cast<double>(i));
			SetTopCurrentValueInConstructionStack(cur_value);

			//check current element
			if(InterpretNodeIntoBoolValue(function))
				result_ocn.push_back(cur_value);
		}

		had_side_effects = PopConstructionContextAndGetExecutionSideEffectFlag();

		//free anything not in filtered list,
		// but only free nodes if the result is still unique, and it won't be if it was accessed
		// need to do this outside of the iteration loop in case anything is accessing the original list
		if(list.unique && !list->GetNeedCycleCheck() && !had_side_effects)
		{
			size_t result_index = 0;
			for(size_t i = 0; i < list_ocn.size(); i++)
			{
				//if there are still results left, check if it matches
				if(result_index < result_ocn.size() && list_ocn[i] == result_ocn[result_index])
					result_index++;
				else //free it
					evaluableNodeManager->FreeNodeTree(list_ocn[i]);
			}
		}
		evaluableNodeManager->FreeNodeIfPossible(list);

		return result_list;
	}

	//if made it here, then list is an assoc
	auto list_mcn = list->GetMappedChildNodesViewOnAssoc();

#ifdef MULTITHREAD_SUPPORT
	size_t num_nodes = list_mcn.size();
	if(en->GetConcurrency() && num_nodes > 1)
	{
		node_stack.PushEvaluableNode(list);
		node_stack.PushEvaluableNode(result_list);
		//set as needing cycle check; concurrency_manager will clear it if it is not needed when finished
		result_list->SetNeedCycleCheck(true);

		std::vector<EvaluableNodeReference> evaluations(num_nodes);

		InterpreterConcurrencyManagerConstructionStackWithResults
			concurrency_manager(this, num_nodes, list, &result_list);

		//kick off interpreters
		size_t node_index = 0;
		for(auto &[node_id, node] : list_mcn)
			concurrency_manager.AddTask<EvaluableNodeReference>(function,
				EvaluableNodeImmediateValueWithType(node_id), node, evaluations[node_index++]);

		concurrency_manager.CompleteConcurrentExecution();

		concurrency_manager.UpdateResultEvaluableNodePropertiesBasedOnNewChildNodes(result_list);
		had_side_effects = concurrency_manager.HadSideEffects();

		//iterate in same order with same node_index
		node_index = 0;
		for(auto &[node_id, node] : list_mcn)
		{
			if(EvaluableNode::ToBool(evaluations[node_index]))
				result_list->SetMappedChildNode(node_id, node);

			//only free nodes if the result is still unique, and it won't be if it was accessed
			if(!had_side_effects)
				evaluableNodeManager->FreeNodeTreeIfPossible(evaluations[node_index]);

			node_index++;
		}
		evaluableNodeManager->FreeNodeIfPossible(list);

		return result_list;
	}
#endif

	if(immediate_result.AnyComplexImmediateType())
	{
		auto [computed, retval] = AttemptSpecializedInterpret(immediate_result,
				[&](auto operation)
				{
				PushNewConstructionContext(list, result_list, EvaluableNodeImmediateValueWithType(0.0), nullptr);

				auto acc = operation.Init();

				//iterate over all child nodes
				for(auto &[cn_id, cn] : list_mcn)
				{
					SetTopCurrentIndexInConstructionStack(cn_id);
					SetTopCurrentValueInConstructionStack(cn);

					//if contained, add to result_list (and let SetMappedChildNode create the string reference)
					if(InterpretNodeIntoBoolValue(function))
						operation.template Step<false>(*this, cn, acc);
				}

				if(!PopConstructionContextAndGetExecutionSideEffectFlag())
					evaluableNodeManager->FreeNodeTreeIfPossible(list);

				return operation.Finish(acc);
				});

		if(computed)
			return retval;
	}

	PushNewConstructionContext(list, result_list,
		EvaluableNodeImmediateValueWithType(StringInternPool::NOT_A_STRING_ID), nullptr);

	//result_list is a copy of list, so it should already be the same size (no need to reserve)
	for(auto &[cn_id, cn] : list_mcn)
	{
		SetTopCurrentIndexInConstructionStack(cn_id);
		SetTopCurrentValueInConstructionStack(cn);

		//if contained, add to result_list (and let SetMappedChildNode create the string reference)
		if(InterpretNodeIntoBoolValue(function))
			result_list->SetMappedChildNode(cn_id, cn);
	}

	had_side_effects = PopConstructionContextAndGetExecutionSideEffectFlag();

	//free anything not in filtered list,
	// but only free nodes if the result is still unique, and it won't be if it was accessed
	// need to do this outside of the iteration loop in case anything is accessing the original list
	if(list.unique && !list->GetNeedCycleCheck() && !had_side_effects)
	{
		auto &list_mcn_vec = list_mcn.GetVector();
		auto &result_mcn_vec = result_list->GetMappedChildNodesViewOnAssoc().GetVector();

		size_t result_index = 0;
		for(size_t i = 0; i < list_mcn_vec.size(); i++)
		{
			//if there are still results left, check if it matches
			if(result_index < result_mcn_vec.size() && list_mcn_vec[i].second == result_mcn_vec[result_index].second)
				result_index++;
			else //free it
				evaluableNodeManager->FreeNodeTree(list_mcn_vec[i].second);
		}
	}
	evaluableNodeManager->FreeNodeIfPossible(list);

	return result_list;
}

static OpcodeInitializer _ENT_WEAVE(ENT_WEAVE, &Interpreter::InterpretNode_ENT_WEAVE, []() {
	OpcodeDetails d;
	d.parameters = OpcodeDetails::ParameterSchema{
		OpcodeDetails::ParameterGroup({"function", OpcodeDetails::DataType::ANY_BASIC, true}),
		OpcodeDetails::ParameterGroup({"values1", OpcodeDetails::DataType::ANY_BASIC}),
		OpcodeDetails::ParameterGroup({"values", OpcodeDetails::DataType::ANY_BASIC, true}, true, 2)
	};
	d.returns = OpcodeDetails::DataType::LIST;
	d.description = R"(Interleaves the values lists optionally by applying a function.  If only `values1` is passed in, then it evaluates to `values1`. If `values1` and `values2` are passed in, or, if more values are passed in but function is null, it interleaves the lists and extends the result to the length of the longest list, filling in the remainder with null.  If any of the value parameters are immediate, then it will repeat that immediate value when weaving.  If the `function` is specified and not null, it pushes a new target scope onto the stack, so that `(current_value)` accesses a list of elements to be woven together from the list, and `(current_index)` accesses the list or assoc index, with `(target)` representing the resulting list or assoc.  The `function` should evaluate to a list, and weave will evaluate to a concatenated list of all of the lists that the function evaluated to.)";
	d.examples = MakeAmalgamExamples({
		{R"&((weave
	[1 2 3]
))&", R"([1 2 3])"},
			{R"&((weave
	[1 3 5]
	[2 4 6]
))&", R"([1 2 3 4 5 6])"},
			{R"&((weave
	.null
	[2 4 6]
	.null
))&", R"([2 .null 4 .null 6 .null])"},
			{R"&((weave
	"a"
	[2 4 6]
))&", R"(["a" 2 @(target .true 0) 4 @(target .true 0) 6])"},
			{R"&((weave
	.null
	[1 4 7]
	[2 5 8]
	[3 6 9]
))&", R"([
	1
	2
	3
	4
	5
	6
	7
	8
	9
])"},
			{R"&((weave
	[1 3 5 7 9 11]
	[2 4 6 8 10 12]
))&", R"([
	1
	2
	3
	4
	5
	6
	7
	8
	9
	10
	11
	12
])"},
			{R"&((weave
	(lambda (current_value))
	[1 3 5 7 9 11]
	[2 4 6 8 10 12]
))&", R"([
	1
	2
	3
	4
	5
	6
	7
	8
	9
	10
	11
	12
])"},
			{R"&((weave
	(lambda
		(map
			(lambda
				(* 2 (current_value))
			)
			(current_value)
		)
	)
	[1 3 5 7 9 11]
	[2 4 6 8 10 12]
))&", R"([
	2
	4
	6
	8
	10
	12
	14
	16
	18
	20
	22
	24
])"},
			{R"&((weave
	(lambda
		[
			(apply
				"min"
				(current_value 1)
			)
		]
	)
	[1 3 4 5 5 6]
	[2 2 3 4 6 7]
))&", R"([1 2 3 4 5 6])"},
			{R"&((weave
	(lambda
		(if
			(<=
				(get (current_value) 0)
				4
			)
			[
				(apply
					"min"
					(current_value 1)
				)
			]
			(current_value)
		)
	)
	[1 3 4 5 5 6]
	[2 2 3 4 6 7]
))&", R"([
	1
	2
	3
	5
	4
	5
	6
	6
	7
])"},
			{R"&((weave
	(lambda
		(if
			(>=
				(first (current_value))
				3
			)
			[
				(first
					(current_value 1)
				)
			]
			[]
		)
	)
	[1 2 3 4 5]
	.null
))&", R"([3 4 5])"}
		});
	d.newTargetScope = true;
	d.valueNewness = OpcodeDetails::OpcodeReturnNewnessType::PARTIAL;
	d.frequencyPer10000Opcodes = 1.5;
	d.opcodeGroup = _opcode_group;
	return d;
});

EvaluableNodeReference Interpreter::InterpretNode_ENT_WEAVE(EvaluableNode *en, EvaluableNodeRequestedValueTypes immediate_result)
{
	auto &ocn = en->GetOrderedChildNodesReference();

	size_t num_params = ocn.size();
	if(num_params < 1) [[unlikely]]
		return EvaluableNodeReference::Null();

	//single list, return itself
	if(ocn.size() == 1)
		return InterpretNode(ocn[0], immediate_result.ToSimplestNodeValue());

	//get the index of the first list to weave based on how many parameters there are
	size_t index_of_first_list = 0;

	auto node_stack = CreateOpcodeStackStateSaver();

	//if a function is specified, then set up appropriate data structures to call the function and move the indices for the index and value parameters
	EvaluableNodeReference function = EvaluableNodeReference::Null();
	if(num_params >= 3)
	{
		index_of_first_list++;

		//need to interpret node here in case function is actually a null
		// null is a special non-function for weave
		function = InterpretNodeWithoutCopyingImmediates(ocn[0]);
		node_stack.PushEvaluableNode(function);
	}

	//interpret all the lists, need to keep those around that are nulls because it ensures that the nulls should be interleaved
	// when a function is not passed in and it ensures that index of the parameters matches the index of the _ variable
	std::vector<EvaluableNodeReference> lists(num_params - index_of_first_list);
	for(size_t list_index = index_of_first_list; list_index < num_params; list_index++)
	{
		lists[list_index - index_of_first_list] = InterpretNode(ocn[list_index]);
		node_stack.PushEvaluableNode(lists[list_index - index_of_first_list]);
	}

	//find the largest of all the lists and the total number of elements
	size_t maximum_list_size = 0;
	size_t total_num_elements = 0;
	for(auto &list : lists)
	{
		if(list != nullptr)
		{
			size_t num_elements = list->GetOrderedChildNodes().size();
			maximum_list_size = std::max(maximum_list_size, num_elements);
			total_num_elements += num_elements;
		}
	}

	//make sure that continuing would not use too much memory
	if(ConstrainedAllocatedNodes()) [[unlikely]]
	{
		if(interpreterConstraints->WouldNewAllocatedNodesExceedConstraint(
			evaluableNodeManager->GetNumberOfUsedNodes() + total_num_elements))
			return EvaluableNodeReference::Null();
	}

	//the result
	EvaluableNodeReference woven_list(evaluableNodeManager->AllocNode(ENT_LIST), true);

	//just lists, interleave
	if(EvaluableNode::IsNull(function))
	{
		woven_list->ReserveOrderedChildNodes(total_num_elements);

		for(auto &list : lists)
		{
			if(list != nullptr && IsEvaluableNodeTypeTerminalNode(list->GetType()))
				woven_list->SetNeedCycleCheck(true);

			woven_list.UpdatePropertiesBasedOnAttachedNode(list);
		}

		//for every index, iterate over every list and if there is an element, put it in the woven list
		for(size_t list_index = 0; list_index < maximum_list_size; list_index++)
		{
			for(auto &list : lists)
			{
				//if immediate, then write out immediate
				if(list == nullptr || IsEvaluableNodeTypeTerminalNode(list->GetType()))
					woven_list->AppendOrderedChildNode(list);
				else if(list->GetOrderedChildNodes().size() > list_index) //only write out if list is long enough
					woven_list->AppendOrderedChildNode(list->GetOrderedChildNodes()[list_index]);
			}
		}

		return woven_list;
	}

	//for every index, iterate over every list and call the function
	for(size_t list_index = 0; list_index < maximum_list_size; list_index++)
	{
		//get all of the values
		EvaluableNode *list_index_values_node = evaluableNodeManager->AllocNode(ENT_LIST);
		list_index_values_node->ReserveOrderedChildNodes(lists.size());
		for(auto &list : lists)
		{
			//if immediate, then write out immediate
			if(list == nullptr || IsEvaluableNodeTypeTerminalNode(list->GetType()))
				list_index_values_node->AppendOrderedChildNode(list);
			else if(list->GetOrderedChildNodes().size() > list_index)
				list_index_values_node->AppendOrderedChildNode(list->GetOrderedChildNodes()[list_index]);
			else //there's no value, so append null so that at least the function can see it
				list_index_values_node->AppendOrderedChildNode(nullptr);
		}

		PushNewConstructionContext(nullptr, woven_list, EvaluableNodeImmediateValueWithType(static_cast<double>(list_index)), list_index_values_node);

		EvaluableNodeReference values_to_weave = InterpretNode(function);

		PopConstructionContextAndGetExecutionSideEffectFlag();

		if(EvaluableNode::IsNull(values_to_weave))
		{
			woven_list->AppendOrderedChildNode(nullptr);
			continue;
		}

		//append as if it were a list
		for(EvaluableNode *cn : values_to_weave->GetOrderedChildNodes())
			woven_list->AppendOrderedChildNode(cn);
		if(values_to_weave->GetOrderedChildNodes().size() > 0)
			woven_list.UpdatePropertiesBasedOnAttachedNode(values_to_weave);

		//the rest of the values have been copied over, so only the top node is potentially freeable
		evaluableNodeManager->FreeNodeIfPossible(values_to_weave);
	}

	return woven_list;
}

static OpcodeInitializer _ENT_REDUCE(ENT_REDUCE, &Interpreter::InterpretNode_ENT_REDUCE, []() {
	OpcodeDetails d;
	d.parameters = OpcodeDetails::ParameterSchema{
		OpcodeDetails::ParameterGroup({"function", OpcodeDetails::DataType::ANY_BASIC}),
		OpcodeDetails::ParameterGroup({"collection", OpcodeDetails::DataType::LIST | OpcodeDetails::DataType::ASSOC})
	};
	d.returns = OpcodeDetails::DataType::ANY_BASIC;
	d.description = R"(For each element in the `collection` after the first one, it evaluates `function` with a new scope on the stack where `(current_value)` accesses each of the elements from the `collection`, `(current_index)` accesses the list or assoc index and `(previous_result)` accesses the previously reduced result.  If the `collection` is empty, null is returned.  If the `collection` is of size one, the single element is returned.)";
	d.examples = MakeAmalgamExamples({
		{R"&((reduce
	(lambda
		(* (current_value) (previous_result))
	)
	[1 2 3 4]
))&", R"(24)"},
			{R"&((reduce
	(lambda
		(* (current_value) (previous_result))
	)
	(associate
		"a"
		1
		"b"
		2
		"c"
		3
		"d"
		4
	)
))&", R"(24)"}
		});
	d.newTargetScope = true;
	d.valueNewness = OpcodeDetails::OpcodeReturnNewnessType::EXISTING;
	d.frequencyPer10000Opcodes = 1.0;
	d.opcodeGroup = _opcode_group;
	return d;
});

EvaluableNodeReference Interpreter::InterpretNode_ENT_REDUCE(EvaluableNode *en, EvaluableNodeRequestedValueTypes immediate_result)
{
	auto &ocn = en->GetOrderedChildNodesReference();
	if(ocn.size() < 2) [[unlikely]]
		return EvaluableNodeReference::Null();

	auto function = InterpretNodeWithoutCopyingImmediates(ocn[0]);
	if(EvaluableNode::IsNull(function)) [[unlikely]]
		return EvaluableNodeReference::Null();

	auto node_stack = CreateOpcodeStackStateSaver(function);

	//get list
	auto list = InterpretNode(ocn[1]);
	if(list == nullptr) [[unlikely]]
		return EvaluableNodeReference::Null();

	EvaluableNodeReference previous_result = EvaluableNodeReference::Null();

	PushNewConstructionContext(list, _null_reference, EvaluableNodeImmediateValueWithType(), nullptr, previous_result);

	if(list->IsAssociativeArray())
	{
		bool first_node = true;
		//iterate over list
		for(auto &[n_id, n] : list->GetMappedChildNodesViewOnAssoc())
		{
			//grab a value if first one
			if(first_node)
			{
				//inform that the first result is not unique; if no side effects and unique result, can free all at once
				previous_result = EvaluableNodeReference(n, false);
				first_node = false;
				continue;
			}

			SetTopCurrentIndexInConstructionStack(n_id);
			SetTopCurrentValueInConstructionStack(n);
			SetTopPreviousResultInConstructionStack(previous_result);
			previous_result = InterpretNode(function);
		}
	}
	else if(list->GetOrderedChildNodes().size() >= 1)
	{
		auto &list_ocn = list->GetOrderedChildNodesReference();
		//inform that the first result is not unique; if no side effects and unique result, can free all at once
		previous_result = EvaluableNodeReference(list_ocn[0], false);

		//iterate over list
		for(size_t i = 1; i < list_ocn.size(); i++)
		{
			SetTopCurrentIndexInConstructionStack(static_cast<double>(i));
			SetTopCurrentValueInConstructionStack(list_ocn[i]);
			SetTopPreviousResultInConstructionStack(previous_result);
			previous_result = InterpretNode(function);
		}
	}

	bool side_effects = PopConstructionContextAndGetExecutionSideEffectFlag();
	if(previous_result.unique && !side_effects)
		evaluableNodeManager->FreeNodeTreeIfPossible(list);

	return previous_result;
}

static OpcodeInitializer _ENT_ASSOCIATE(ENT_ASSOCIATE, &Interpreter::InterpretNode_ENT_ASSOCIATE, []() {
	OpcodeDetails d;
	d.parameters = OpcodeDetails::ParameterSchema(OpcodeDetails::ChildNodeStructureType::PAIRED,
	{
		OpcodeDetails::ParameterGroup({"index", OpcodeDetails::DataType::ANY_BASIC, true},
			{"value", OpcodeDetails::DataType::ANY_BASIC, true}, true)
	});
	d.returns = OpcodeDetails::DataType::ASSOC;
	d.allowsConcurrency = true;
	d.description = R"(Evaluates to the assoc, where each pair of parameters (e.g., `index1` and `value1`) comprises a index/value pair.  Pushes a new target scope such that `(target)`, `(current_index)`, and `(current_value)` access the assoc, the current index, and the current value.)";
	d.examples = MakeAmalgamExamples({
		{R"&((unparse
	(associate
		"a"
		1
		"b"
		2
		"c"
		3
		4
		"d"
	)
))&", R"("{a 1 b 2 c 3 4 \"d\"}")"}
		});
	d.newTargetScope = true;
	d.valueNewness = OpcodeDetails::OpcodeReturnNewnessType::PARTIAL;
	d.frequencyPer10000Opcodes = 4.5;
	d.opcodeGroup = _opcode_group;
	return d;
});

EvaluableNodeReference Interpreter::InterpretNode_ENT_ASSOCIATE(EvaluableNode *en, EvaluableNodeRequestedValueTypes immediate_result)
{
	//use stack to lock it in place, but copy it back to temporary before returning
	EvaluableNodeReference new_assoc(evaluableNodeManager->AllocNode(ENT_ASSOC), true);

	auto &ocn = en->GetOrderedChildNodesReference();
	size_t num_nodes = ocn.size();

	if(num_nodes > 0)
	{
		new_assoc->ReserveMappedChildNodes(num_nodes / 2);

	#ifdef MULTITHREAD_SUPPORT
		if(en->GetConcurrency() && num_nodes > 1)
		{
			auto node_stack = CreateOpcodeStackStateSaver(new_assoc);
			//set as needing cycle check; concurrency_manager will clear it if it is not needed when finished
			new_assoc->SetNeedCycleCheck(true);

			//get keys
			std::vector<StringInternPool::StringID> keys;
			keys.reserve(num_nodes / 2);

			for(size_t i = 0; i + 1 < num_nodes; i += 2)
				keys.push_back(InterpretNodeIntoStringIDValueWithReference(ocn[i]));

			std::vector<EvaluableNodeReference> results(num_nodes / 2);

			InterpreterConcurrencyManagerConstructionStackWithResults
				concurrency_manager(this, num_nodes / 2, en, &new_assoc);

			//kick off interpreters
			for(size_t node_index = 0; node_index + 1 < num_nodes; node_index += 2)
				concurrency_manager.AddTask<EvaluableNodeReference>(ocn[node_index + 1],
					EvaluableNodeImmediateValueWithType(keys[node_index / 2]), nullptr, results[node_index / 2]);

			concurrency_manager.CompleteConcurrentExecution();

			concurrency_manager.UpdateResultEvaluableNodePropertiesBasedOnNewChildNodes(new_assoc);

			//add results to assoc
			for(size_t i = 0; i < num_nodes / 2; i++)
			{
				auto key_sid = keys[i];
				auto &value = results[i];

				//add it to the list
				new_assoc->SetMappedChildNodeWithReferenceHandoff(key_sid, value);
			}

			return new_assoc;
		}
	#endif

		//construction stack has a reference, so no KeepNodeReference isn't needed for anything referenced
		PushNewConstructionContext(en, new_assoc, EvaluableNodeImmediateValueWithType(StringInternPool::NOT_A_STRING_ID), nullptr);

		for(size_t i = 0; i < num_nodes; i += 2)
		{
			//get key
			StringInternPool::StringID key_sid = InterpretNodeIntoStringIDValueWithReference(ocn[i], true);

			SetTopCurrentIndexInConstructionStack(key_sid);

			//compute the value, but make sure have another node
			EvaluableNodeReference value = EvaluableNodeReference::Null();
			if(i + 1 < num_nodes)
				value = InterpretNode(ocn[i + 1]);

			//handoff the reference from index_value to the assoc
			new_assoc->SetMappedChildNodeWithReferenceHandoff(key_sid, value);
			new_assoc.UpdatePropertiesBasedOnAttachedNode(value);
		}

		PopConstructionContextAndGetExecutionSideEffectFlag();
	}

	return new_assoc;
}

static OpcodeInitializer _ENT_ZIP(ENT_ZIP, &Interpreter::InterpretNode_ENT_ZIP, []() {
	OpcodeDetails d;
	d.parameters = OpcodeDetails::ParameterSchema(OpcodeDetails::ChildNodeStructureType::ORDERED,
	{
		OpcodeDetails::ParameterGroup({"function", OpcodeDetails::DataType::ANY_BASIC, true}),
		OpcodeDetails::ParameterGroup({"indices", OpcodeDetails::DataType::LIST}),
		OpcodeDetails::ParameterGroup({"values", OpcodeDetails::DataType::ANY_BASIC, true})
	});
	d.returns = OpcodeDetails::DataType::ASSOC;
	d.description = R"(Evaluates to a new assoc where `indices` are the keys and `values` are the values, with corresponding positions in the list matched.  If the `values` is omitted and only one parameter is specified, then it will use nulls for each of the values.  If `values` is not a list, then all of the values in the assoc returned are set to the same value.  When two parameters are specified, it is the `indices` and `values`.  When three values are specified, it is the `function`, indices, and values.  The parameter `values` defaults to null and `function` defaults to `(lambda (current_value))`.  When there is a collision of indices, `function` is called with a of new target scope pushed onto the stack, so that `(current_value)` accesses a list of elements from the list, `(current_index)` accesses the list or assoc index if it is not already reduced, and `(target)` represents the original list or assoc.  When evaluating `function`, existing indices will be overwritten.  If `function` is a simple sum of values, i.e. `(lambda (+ (current_value) (current_value 1))), it will use an accelerated path and return a list of uniquely referenced accumulated numbers.)";
	d.examples = MakeAmalgamExamples({
		{R"&((unparse
	(zip
		["a" "b" "c" "d"]
		[1 2 3 4]
	)
))&", R"("{a 1 b 2 c 3 d 4}")"},
			{R"&((unparse
	(zip
		["a" "b" "c" "d"]
	)
))&", R"("{a .null b .null c .null d .null}")"},
			{R"&((unparse
	(zip
		["a" "b" "c" "d"]
		3
	)
))&", R"("{a 3 b (target .true \"a\") c (target .true \"a\") d (target .true \"a\")}")"},
			{R"&((unparse
	(zip
		(lambda (current_value))
		["a" "b" "c" "d" "a"]
		[1 2 3 4 4]
	)
))&", R"("{a 4 b 2 c 3 d 4}")"},
			{R"&((unparse
	(zip
		(lambda
			(+
				(current_value 1)
				(current_value)
			)
		)
		["a" "b" "c" "d" "a"]
		[1 2 3 4 4]
	)
))&", R"("{a 5 b 2 c 3 d 4}")"},
			{R"&((unparse
	(zip
		(lambda
			(+
				(current_value 1)
				(current_value)
			)
		)
		["a" "b" "c" "d" "a"]
		1
	)
))&", R"("{a 2 b 1 c 1 d 1}")"}
		});
	d.newTargetScope = true;
	d.valueNewness = OpcodeDetails::OpcodeReturnNewnessType::PARTIAL;
	d.frequencyPer10000Opcodes = 18.0;
	d.opcodeGroup = _opcode_group;
	return d;
});

EvaluableNodeReference Interpreter::InterpretNode_ENT_ZIP(EvaluableNode *en, EvaluableNodeRequestedValueTypes immediate_result)
{
	auto &ocn = en->GetOrderedChildNodesReference();
	size_t num_params = ocn.size();
	if(num_params < 1) [[unlikely]]
		return EvaluableNodeReference::Null();

	//get the indices of the parameters based on how many there are
	size_t index_list_index = 0;
	size_t value_list_index = 1;

	auto node_stack = CreateOpcodeStackStateSaver();

	//if a function is specified, then set up appropriate data structures to call the function and move the indices for the index and value parameters
	EvaluableNodeReference function = EvaluableNodeReference::Null();
	if(num_params == 3)
	{
		index_list_index++;
		value_list_index++;

		function = InterpretNodeWithoutCopyingImmediates(ocn[0]);
		node_stack.PushEvaluableNode(function);
	}

	//attempt to get indices, the keys of the assoc
	auto index_list = InterpretNodeForImmediateUse(ocn[index_list_index]);
	if(EvaluableNode::IsNull(index_list))
	{
		EvaluableNodeReference result(evaluableNodeManager->AllocNode(ENT_ASSOC), true);
		return result;
	}

	//attempt to get the value(s) of the assoc
	EvaluableNodeReference value_list = EvaluableNodeReference::Null();
	if(ocn.size() > value_list_index)
	{
		node_stack.PushEvaluableNode(index_list);
		value_list = InterpretNode(ocn[value_list_index]);
		node_stack.PopEvaluableNode();
	}

	//set up the result
	EvaluableNodeReference result(evaluableNodeManager->AllocNode(ENT_ASSOC), true);
	//values will be placed in, so it should be updated as if it will contain them all
	if(value_list != nullptr)
		result.UpdatePropertiesBasedOnAttachedNode(value_list, true);

	bool value_list_is_a_list = (EvaluableNode::GetNodeType(value_list) == ENT_LIST);
	bool free_value_list_node = false;

	bool combine_with_addition = false;
	bool combine_with_function = false;

	if(!EvaluableNode::IsNull(function))
	{
		//if combining collisions by addition, a common operation, use this fast path
		if(function->GetType() == ENT_ADD)
		{
			auto &function_ocn = function->GetOrderedChildNodesReference();
			if(function_ocn.size() == 2)
			{
				bool current_value_with_0 = false;
				bool current_value_with_1 = false;

				for(size_t i = 0; i < 2; i++)
				{
					if(EvaluableNode::GetNodeType(function_ocn[i]) == ENT_CURRENT_VALUE)
					{
						auto &cv_ocn = function_ocn[i]->GetOrderedChildNodesReference();
						if(cv_ocn.size() >= 1 && EvaluableNode::ToNumber(cv_ocn[0]) == 1.0)
							current_value_with_1 = true;
						else if(cv_ocn.size() == 0 || EvaluableNode::ToNumber(cv_ocn[0]) == 0.0)
							current_value_with_0 = true;
					}
				}

				if(current_value_with_0 && current_value_with_1)
				{
					combine_with_addition = true;
					free_value_list_node = true;
				}
			}
		}

		if(!combine_with_addition && !EvaluableNode::IsNull(function))
		{
			node_stack.PushEvaluableNode(index_list);
			node_stack.PushEvaluableNode(value_list);
			combine_with_function = true;
		}
	}
	else //not a function
	{
		if(value_list_is_a_list)
			free_value_list_node = true;
	}

	auto &index_list_ocn = index_list->GetOrderedChildNodes();
	result->ReserveMappedChildNodes(index_list_ocn.size());
	for(size_t i = 0; i < index_list_ocn.size(); i++)
	{
		//convert index to string
		EvaluableNode *index = index_list_ocn[i];

		//obtain the index, reusing the sid reference if possible
		StringInternPool::StringID index_sid = string_intern_pool.emptyStringId;
		if(index_list.unique)
			index_sid = EvaluableNode::ToStringIDTakingReferenceAndClearing(index, false, true);
		else
			index_sid = EvaluableNode::ToStringIDWithReference(index, true);

		//get value
		EvaluableNode *value = nullptr;
		if(value_list_is_a_list)
		{
			auto &vl_ocn = value_list->GetOrderedChildNodesReference();
			if(i < vl_ocn.size())
				value = vl_ocn[i];
		}
		else //not a list, so just use the value itself
		{
			value = value_list;
			//reusing the value, so can't be cycle free in the result
			result->SetNeedCycleCheck(true);
		}

		//if no function, then just put value into the appropriate slot for the index
		if(combine_with_addition)
		{
			auto [location, inserted] = result->SetMappedChildNodeWithReferenceHandoff(index_sid, value, false);

			//if inserted, need to make a copy because it is possible that future indicies
			// will modify the value, otherwise accumulate
			if(inserted)
				(*location) = evaluableNodeManager->AllocNode(EvaluableNode::ToNumber(value));
			else
				(*location)->GetNumberValueReference() += EvaluableNode::ToNumber(value);

			//don't need to call result.UpdatePropertiesBasedOnAttachedNode
			// because it remains unique, idempotent, and cycle-free
		}
		else if(!combine_with_function)
		{
			result->SetMappedChildNodeWithReferenceHandoff(index_sid, value, true);
		}
		else //has a function, so handle collisions appropriately
		{
			auto [location, inserted] = result->SetMappedChildNodeWithReferenceHandoff(index_sid, value, false);
			if(!inserted)
			{
				//collision occurred, so call function
				PushNewConstructionContext(nullptr, result, EvaluableNodeImmediateValueWithType(index_sid), *location);
				PushNewConstructionContext(nullptr, result, EvaluableNodeImmediateValueWithType(index_sid), value);

				EvaluableNodeReference collision_result = InterpretNode(function);

				PopConstructionContextAndGetExecutionSideEffectFlag();
				PopConstructionContextAndGetExecutionSideEffectFlag();

				*location = collision_result;
				result.UpdatePropertiesBasedOnAttachedNode(collision_result);
			}
		}
	}

	//the index list has been converted to strings, so therefore can be freed
	evaluableNodeManager->FreeNodeTreeIfPossible(index_list);

	//if combined with addition, then every value inserted was unique
	if(combine_with_addition && value_list.unique)
		evaluableNodeManager->FreeNodeTreeIfPossible(value_list);
	else if(free_value_list_node)
		evaluableNodeManager->FreeNodeIfPossible(value_list);

	return result;
}

static OpcodeInitializer _ENT_UNZIP(ENT_UNZIP, &Interpreter::InterpretNode_ENT_UNZIP, []() {
	OpcodeDetails d;
	d.parameters = OpcodeDetails::ParameterSchema(OpcodeDetails::ChildNodeStructureType::ORDERED,
	{
		OpcodeDetails::ParameterGroup({"collection", OpcodeDetails::DataType::LIST | OpcodeDetails::DataType::ASSOC}),
		OpcodeDetails::ParameterGroup({"indices", OpcodeDetails::DataType::LIST})
	});
	d.returns = OpcodeDetails::DataType::LIST;
	d.description = R"(Evaluates to a new list, using `indices` to look up each value from the `collection` in the same order as each index is specified in `indices`.)";
	d.examples = MakeAmalgamExamples({
		{R"&((unzip
	[1 2 3]
	[0 -1 1]
))&", R"([1 3 2])"},
			{R"&((unzip
	(associate "a" 1 "b" 2 "c" 3)
	["a" "b"]
))&", R"([1 2])"}
		});
	d.valueNewness = OpcodeDetails::OpcodeReturnNewnessType::PARTIAL;
	d.frequencyPer10000Opcodes = 8.0;
	d.opcodeGroup = _opcode_group;
	return d;
});

EvaluableNodeReference Interpreter::InterpretNode_ENT_UNZIP(EvaluableNode *en, EvaluableNodeRequestedValueTypes immediate_result)
{
	auto &ocn = en->GetOrderedChildNodesReference();
	if(ocn.size() < 2) [[unlikely]]
		return EvaluableNodeReference::Null();

	EvaluableNodeReference zipped = InterpretNodeWithoutCopyingImmediates(ocn[0]);

	if(EvaluableNode::IsNull(zipped)) [[unlikely]]
		return EvaluableNodeReference(evaluableNodeManager->AllocNode(ENT_LIST), true);

	auto node_stack = CreateOpcodeStackStateSaver(zipped);
	auto index_list = InterpretNodeForImmediateUse(ocn[1]);
	node_stack.PopEvaluableNode();

	if(EvaluableNode::IsNull(index_list)) [[unlikely]]
		return EvaluableNodeReference(evaluableNodeManager->AllocNode(ENT_LIST), true);

	auto &index_list_ocn = index_list->GetOrderedChildNodes();

	//don't apply optimizations if there are no nodes; let calling opcodes handle those edge cases
	if(immediate_result.AnyComplexImmediateType() && index_list_ocn.size() > 0)
	{
		auto [computed, retval] = AttemptSpecializedInterpret(immediate_result, [&](auto operation)
			{
				auto acc = operation.Init();

				if(zipped->IsAssociativeArray())
				{
					auto zipped_mcn = zipped->GetMappedChildNodesViewOnAssoc();
					for(auto &index : index_list_ocn)
					{
						auto [valid, index_sid] = EvaluableNode::ToStringIDIfExists(index, true);
						if(!valid)
						{
							operation.template Step<false>(*this, nullptr, acc);
							continue;
						}

						auto found_index = zipped_mcn.find(index_sid);
						if(found_index != end(zipped_mcn))
							operation.template Step<false>(*this, found_index->second, acc);
						else
							operation.template Step<false>(*this, nullptr, acc);
					}
				}
				else if(zipped->IsOrderedArray())
				{
					auto &zipped_ocn = zipped->GetOrderedChildNodes();
					for(auto &index : index_list_ocn)
					{
						double index_value = EvaluableNode::ToNumber(index);
						if(index_value < 0)
						{
							index_value += zipped_ocn.size();
							if(index_value < 0) //clamp at zero
								index_value = 0;
						}

						if(index_value < zipped_ocn.size())
							operation.template Step<false>(*this, zipped_ocn[static_cast<size_t>(index_value)], acc);
						else
							operation.template Step<false>(*this, nullptr, acc);
					}
				}

				evaluableNodeManager->FreeNodeTreeIfPossible(index_list);
				evaluableNodeManager->FreeNodeTreeIfPossible(zipped);
				return operation.Finish(acc);
			});

		if(computed)
			return retval;
	}

	EvaluableNodeReference result(evaluableNodeManager->AllocNode(ENT_LIST), true);

	result.UpdatePropertiesBasedOnAttachedNode(zipped, true);
	size_t num_indices = index_list_ocn.size();
	//can't guarantee cycle free since an index could be duplicated
	if(num_indices > 1)
		result.SetNeedCycleCheck(true);

	auto &result_ocn = result->GetOrderedChildNodesReference();
	result_ocn.reserve(num_indices);

	if(EvaluableNode::IsAssociativeArray(zipped))
	{
		auto zipped_mcn = zipped->GetMappedChildNodesViewOnAssoc();
		for(auto &index : index_list_ocn)
		{
			auto [valid, index_sid] = EvaluableNode::ToStringIDIfExists(index, true);
			if(!valid)
			{
				result_ocn.push_back(nullptr);
				continue;
			}

			auto found_index = zipped_mcn.find(index_sid);
			if(found_index != end(zipped_mcn))
				result_ocn.push_back(found_index->second);
			else
				result_ocn.push_back(nullptr);
		}
	}
	else //ordered list
	{
		auto &zipped_ocn = zipped->GetOrderedChildNodes();
		for(auto &index : index_list_ocn)
		{
			double index_value = EvaluableNode::ToNumber(index);
			if(index_value < 0)
			{
				index_value += zipped_ocn.size();
				if(index_value < 0) //clamp at zero
					index_value = 0;
			}

			if(index_value < zipped_ocn.size())
				result_ocn.push_back(zipped_ocn[static_cast<size_t>(index_value)]);
			else
				result_ocn.push_back(nullptr);
		}
	}

	evaluableNodeManager->FreeNodeTreeIfPossible(index_list);
	//don't need the top node of the zipped anymore
	evaluableNodeManager->FreeNodeIfPossible(zipped);
	return result;
}

static OpcodeInitializer _ENT_REVERSE(ENT_REVERSE, &Interpreter::InterpretNode_ENT_REVERSE, []() {
	OpcodeDetails d;
	d.parameters = OpcodeDetails::ParameterSchema{
		OpcodeDetails::ParameterGroup({"collection", OpcodeDetails::DataType::LIST | OpcodeDetails::DataType::ASSOC}),
	};
	d.returns = (OpcodeDetails::DataType::LIST | OpcodeDetails::DataType::ASSOC);
	d.description = R"(Returns a new list or assoc containing the `collection` with its elements in reversed order.)";
	d.examples = MakeAmalgamExamples({
		{R"&((reverse
	[1 2 3 4 5]
))&", R"([5 4 3 2 1])"},
{R"&((reverse
	{a 1 b 2 c 3 d 4 e 5}
))&", R"({
		e 5
		d 4
		c 3
		b 2
		a 1
})"}
		});
	d.valueNewness = OpcodeDetails::OpcodeReturnNewnessType::PARTIAL;
	d.frequencyPer10000Opcodes = 0.5;
	d.opcodeGroup = _opcode_group;
	return d;
});

EvaluableNodeReference Interpreter::InterpretNode_ENT_REVERSE(EvaluableNode *en, EvaluableNodeRequestedValueTypes immediate_result)
{
	auto &ocn = en->GetOrderedChildNodesReference();
	if(ocn.size() < 1) [[unlikely]]
		return EvaluableNodeReference::Null();

	//get the list to reverse
	auto list = InterpretNode(ocn[0], immediate_result.ToSimplestNodeValue());
	if(EvaluableNode::IsNull(list) || list->IsTerminal()) [[unlikely]]
		return EvaluableNodeReference::Null();

	//make sure it is an editable copy
	evaluableNodeManager->EnsureNodeIsModifiable(list, true, false);

	if(list->IsAssociativeArray())
	{
		auto list_mcn = list->GetMappedChildNodesView();
		auto vec_map = std::move(list_mcn.ExtractVectorMap());
		std::reverse(begin(vec_map), end(vec_map));
		list_mcn = std::move(vec_map);
	}
	else if(list->IsOrderedArray())
	{
		auto &list_ocn = list->GetOrderedChildNodesReference();
		std::reverse(begin(list_ocn), end(list_ocn));
	}

	return list;
}

static OpcodeInitializer _ENT_SORT(ENT_SORT, &Interpreter::InterpretNode_ENT_SORT, []() {
	OpcodeDetails d;
	d.parameters = OpcodeDetails::ParameterSchema(OpcodeDetails::ChildNodeStructureType::ORDERED,
	{
		OpcodeDetails::ParameterGroup({"function", OpcodeDetails::DataType::ANY_BASIC, true}),
		OpcodeDetails::ParameterGroup({"collection", OpcodeDetails::DataType::LIST | OpcodeDetails::DataType::ASSOC}),
		OpcodeDetails::ParameterGroup({"k", OpcodeDetails::DataType::NUMBER, true})
	});
	d.returns = (OpcodeDetails::DataType::LIST | OpcodeDetails::DataType::ASSOC);
	d.description = "Returns a new list or assoc containing the elements from `collection` sorted in increasing order by value, regardless of whether `collection` is an assoc or list.  If `function` is null or true it sorts ascending, if false it sorts descending, and if any other value it pushes a pair of new scope onto the stack with `(current_value)` and `(current_value 1)` accessing a pair of elements from the list, and evaluates `function`.  The function should return a number, positive if `(current_value)` is greater meaning that `(current_value)` should come after `(current_value 1)`, negative if `(current_value 1)` is greater and should come after `(current_value)`, or 0 if equal.  If `k` is specified in addition to `function` and not null, then it will only return the `k` smallest values sorted in order, or, if `k` is negative, it will return the highest `k` values using the absolute value of `k`.";
	d.examples = MakeAmalgamExamples({
		{R"&((sort
	[4 9 3 5 1]
))&", R"([1 3 4 5 9])"},
			{R"&((sort
	{
		a 4
		b 9
		c 3
		d 5
		e 1
	}
))&", R"({
		e 1
		c 3
		a 4
		d 5
		b 9
})"},
			{R"&((sort
	[
		"n"
		"b"
		"hello"
		"soy"
		4
		1
		3.2
		[1 2 3]
	]
))&", R"([
	1
	3.2
	4
	[1 2 3]
	"b"
	"hello"
	"n"
	"soy"
])"},
			{R"&((sort
	[
		1
		"1x"
		"10"
		20
		"z2"
		"z10"
		"z100"
	]
))&", R"([
	1
	20
	"1x"
	"10"
	"z2"
	"z10"
	"z100"
])"},
			{R"&((sort
	[
		1
		"001x"
		"010"
		20
		"z002"
		"z010"
		"z100"
	]
))&", R"([
	1
	20
	"001x"
	"010"
	"z002"
	"z010"
	"z100"
])"},
			{R"&((sort
	(lambda
		(-
			(current_value)
			(current_value 1)
		)
	)
	[4 9 3 5 1]
))&", R"([1 3 4 5 9])"},
			{R"&((sort
	(lambda
		(- (rand) (rand))
	)
	(range 0 10)
))&", R"([
		10
		8
		9
		1
		6
		4
		7
		5
		3
		2
		0
])"},
			{R"&((sort
	[
		"2020-06-08 lunes 11.33.36"
		"2020-06-08 lunes 11.32.47"
		"2020-06-08 lunes 11.32.49"
		"2020-06-08 lunes 11.32.37"
		"2020-06-08 lunes 11.33.48"
		"2020-06-08 lunes 11.33.40"
		"2020-06-08 lunes 11.33.45"
		"2020-06-08 lunes 11.33.42"
		"2020-06-08 lunes 11.33.47"
		"2020-06-08 lunes 11.33.43"
		"2020-06-08 lunes 11.33.38"
		"2020-06-08 lunes 11.33.39"
		"2020-06-08 lunes 11.32.36"
		"2020-06-08 lunes 11.32.38"
		"2020-06-08 lunes 11.33.37"
		"2020-06-08 lunes 11.32.58"
		"2020-06-08 lunes 11.33.44"
		"2020-06-08 lunes 11.32.48"
		"2020-06-08 lunes 11.32.46"
		"2020-06-08 lunes 11.32.57"
		"2020-06-08 lunes 11.33.41"
		"2020-06-08 lunes 11.32.39"
		"2020-06-08 lunes 11.32.59"
		"2020-06-08 lunes 11.32.56"
		"2020-06-08 lunes 11.33.46"
	]
))&", R"([
	"2020-06-08 lunes 11.32.36"
	"2020-06-08 lunes 11.32.37"
	"2020-06-08 lunes 11.32.38"
	"2020-06-08 lunes 11.32.39"
	"2020-06-08 lunes 11.32.46"
	"2020-06-08 lunes 11.32.47"
	"2020-06-08 lunes 11.32.48"
	"2020-06-08 lunes 11.32.49"
	"2020-06-08 lunes 11.32.56"
	"2020-06-08 lunes 11.32.57"
	"2020-06-08 lunes 11.32.58"
	"2020-06-08 lunes 11.32.59"
	"2020-06-08 lunes 11.33.36"
	"2020-06-08 lunes 11.33.37"
	"2020-06-08 lunes 11.33.38"
	"2020-06-08 lunes 11.33.39"
	"2020-06-08 lunes 11.33.40"
	"2020-06-08 lunes 11.33.41"
	"2020-06-08 lunes 11.33.42"
	"2020-06-08 lunes 11.33.43"
	"2020-06-08 lunes 11.33.44"
	"2020-06-08 lunes 11.33.45"
	"2020-06-08 lunes 11.33.46"
	"2020-06-08 lunes 11.33.47"
	"2020-06-08 lunes 11.33.48"
])"},
			{R"&((sort
	.null
	[4 9 3 5 1]
	2
))&", R"([1 3])"},
			{R"&((sort
	.null
	[4 9 3 5 1]
	-2
))&", R"([5 9])"},
			{R"&((sort
	(lambda
		(-
			(current_value)
			(current_value 1)
		)
	)
	[4 9 3 5 1]
	2
))&", R"([1 3])"},
			{R"&((sort
	(lambda
		(-
			(current_value)
			(current_value 1)
		)
	)
	[4 9 3 5 1]
	-2
))&", R"([5 9])"},
			{ R"&((sort
	(lambda
		(-
			(current_value)
			(current_value 1)
		)
	)
	{c 4 e 9 b 3 d 5 a 1}
	-2
))&", R"({d 5 e 9})" }
		});
	d.newTargetScope = true;
	d.valueNewness = OpcodeDetails::OpcodeReturnNewnessType::PARTIAL;
	d.frequencyPer10000Opcodes = 3.0;
	d.opcodeGroup = _opcode_group;
	return d;
});

//ensures a max-heap is built in-place
template<class RandomIt, class Compare>
static inline void DeterministicSiftDown(RandomIt first, size_t n, size_t i, Compare const &comp)
{
	while(2 * i + 1 < n)
	{
		size_t child = 2 * i + 1;
		//pick the larger child (max heap)
		if(child + 1 < n && comp(*(first + child), *(first + child + 1)))
			child++;

		if(comp(*(first + i), *(first + child)))
		{
			std::iter_swap(first + i, first + child);
			i = child;
		}
		else
		{
			break;
		}
	}
}

//like std::partial_sort, but guaranteed to behave the same regardless of the platform
template<class RandomIt, class Compare>
static inline void DeterministicPartialSort(RandomIt first, RandomIt middle, RandomIt last, Compare &comp)
{
	if(first == middle)
		return;

	size_t k = static_cast<size_t>(std::distance(first, middle));
	if(k == 0)
		return;

	//build a max-heap of the first k elements, make sure to include i = 0
	for(size_t i = (k / 2); i-- > 0;)
		DeterministicSiftDown(first, k, i, comp);

	//process the remaining elements
	//for each element, if it's smaller than the heap root, replace root and sift down
	for(RandomIt it = middle; it != last; ++it)
	{
		if(comp(*it, *first))
		{
			//it is smaller than current max
			std::iter_swap(first, it);
			DeterministicSiftDown(first, k, 0, comp);
		}
	}

	//the first k elements are now the smallest, but in max-heap order
	//sort into ascending order
	for(size_t i = k - 1; i > 0; --i)
	{
		//move max to the end of the heap
		std::iter_swap(first, first + i);
		DeterministicSiftDown(first, i, 0, comp);
	}
}

//helper function for DeterministicSort
template<class RandomIt, class Compare>
static inline void DeterministicMergeInPlace(RandomIt first, RandomIt mid, RandomIt last,
	typename std::iterator_traits<RandomIt>::value_type *buffer, Compare &comp)
{
	//copy the left partition into the temporary buffer
	size_t left_size = std::distance(first, mid);
	for(size_t i = 0; i < left_size; ++i)
		buffer[i] = std::move(*(first + i));

	auto left_it = buffer;
	auto left_end = buffer + left_size;
	auto right_it = mid;
	auto target_it = first;

	while(left_it != left_end && right_it != last)
	{
		if(comp(*left_it, *right_it))
		{
			*target_it = std::move(*left_it);
			++left_it;
		}
		else
		{
			*target_it = std::move(*right_it);
			++right_it;
		}
		++target_it;
	}

	//move any remaining elements from the buffer back to the container
	while(left_it != left_end)
	{
		*target_it = std::move(*left_it);
		++left_it;
		++target_it;
	}
}

//performs a stable merge sort of source which will be modified and is not constant
// from start_index to end_index into destination; uses comp for comparison
//performs a bottom-up merge sort
template<class RandomIt, class Compare>
static inline void DeterministicSort(RandomIt first, RandomIt last, Compare comp)
{
	size_t n = std::distance(first, last);
	if(n < 2)
		return;

	using ValueType = typename std::iterator_traits<RandomIt>::value_type;

	std::vector<ValueType> buffer(n);
	ValueType *buffer_ptr = buffer.data();

	for(size_t width = 1; width < n; width *= 2)
	{
		for(size_t i = 0; i < n; i += 2 * width)
		{
			RandomIt it_start = first + i;

			if(i + width >= n)
				break;

			RandomIt it_mid = first + (i + width);

			size_t end_offset = std::min(i + 2 * width, (size_t)n);
			RandomIt it_end = first + end_offset;

			DeterministicMergeInPlace(it_start, it_mid, it_end, buffer_ptr + i, comp);
		}
	}
}

EvaluableNodeReference Interpreter::InterpretNode_ENT_SORT(EvaluableNode *en, EvaluableNodeRequestedValueTypes immediate_result)
{
	auto &ocn = en->GetOrderedChildNodesReference();
	if(ocn.size() < 1) [[unlikely]]
		return EvaluableNodeReference::Null();

	size_t list_index = (ocn.size() == 1 ? 0 : 1);

	auto list = InterpretNode(ocn[list_index], immediate_result.ToSimplestNodeValue());
	if(EvaluableNode::IsNull(list)) [[unlikely]]
		return EvaluableNodeReference::Null();
	if(list->IsTerminal()) [[unlikely]]
		return list;

	bool child_nodes_freeable = list.unique && !list->GetNeedCycleCheck();
	evaluableNodeManager->EnsureNodeIsModifiable(list, true, false);

	auto node_stack = CreateOpcodeStackStateSaver();
	EvaluableNodeReference function = EvaluableNodeReference::Null();
	EvaluableNodeType function_type = ENT_BOOL;
	bool ascending = true;

	//if evaluating function comparisons, it is possible that list is in an unusual state
	//that might be missing nodes, which could be garbage collected
	//in that case, this will contain a copy for garbage collection protection that can be freed at the end
	EvaluableNode *reference_list = nullptr;
	if(ocn.size() >= 2)
	{
		node_stack.PushEvaluableNode(list);

		reference_list = evaluableNodeManager->AllocNode(list);
		node_stack.PushEvaluableNode(reference_list);

		function = InterpretNodeForImmediateUse(ocn[0]);

		if(EvaluableNode::IsNull(function))
		{
			function_type = ENT_BOOL;
		}
		else
		{
			function_type = function->GetType();
			if(function_type == ENT_BOOL)
				ascending = EvaluableNode::ToBool(function);
			else //will need to execute function, so save it
				node_stack.PushEvaluableNode(function);
		}
	}

	size_t highest_k = 0;
	size_t lowest_k = 0;
	if(ocn.size() > 2)
	{
		double k = InterpretNodeIntoNumberValue(ocn[2]);
		if(k > 0)
			lowest_k = static_cast<size_t>(k);
		else if(k < 0)
			highest_k = static_cast<size_t>(-k);
		//else nan, leave both as zero
	}

	CustomEvaluableNodeComparator comparator_ascending(this, function, list, true);
	CustomEvaluableNodeComparator comparator_descending(this, function, list, false);

	auto process_sort = [&](auto &container, auto comp_ascending, auto comparator_descending,
			auto get_node, auto free_child_nodes)
		{
			auto size = container.size();
			if(highest_k > 0 && highest_k < size)
			{
				auto split_it = begin(container) + highest_k;
				if(ascending)
					DeterministicSort(begin(container), end(container), comparator_descending);
				else
					DeterministicSort(begin(container), end(container), comp_ascending);

				if(free_child_nodes())
				{
					for(auto it = split_it; it != end(container); ++it)
						evaluableNodeManager->FreeNodeTree(get_node(*it));
				}

				//need to remove string references if removing keys
				if constexpr(std::is_same_v<decltype(container), EvaluableNode::SmallAssocType &>)
				{
					for(auto it = split_it; it != end(container); ++it)
						string_intern_pool.DestroyStringReference(it->first);
				}

				container.erase(split_it, end(container));

				std::reverse(begin(container), end(container));
			}
			else if(lowest_k > 0 && lowest_k < size)
			{
				auto split_it = begin(container) + lowest_k;
				if(ascending)
					DeterministicSort(begin(container), end(container), comp_ascending);
				else
					DeterministicSort(begin(container), end(container), comparator_descending);

				if(free_child_nodes())
				{
					for(auto it = split_it; it != end(container); ++it)
						evaluableNodeManager->FreeNodeTree(get_node(*it));
				}

				//need to remove string references if removing keys
				if constexpr(std::is_same_v<decltype(container), EvaluableNode::SmallAssocType &>)
				{
					for(auto it = split_it; it != end(container); ++it)
						string_intern_pool.DestroyStringReference(it->first);
				}

				container.erase(split_it, end(container));
			}
			else
			{
				if(ascending)
					DeterministicSort(begin(container), end(container), comp_ascending);
				else
					DeterministicSort(begin(container), end(container), comparator_descending);
			}
		};

	if(list->IsAssociativeArray())
	{
		auto assoc_mcn = list->GetMappedChildNodesView();
		auto vector_assoc = std::move(assoc_mcn.ExtractVectorMap());

		if(function_type == ENT_BOOL)
			process_sort(vector_assoc,
				[](auto &a, auto &b) { return EvaluableNode::IsIteratorValueStrictlyLessThan(a, b); },
				[](auto &a, auto &b) { return EvaluableNode::IsIteratorValueStrictlyGreaterThan(a, b); },
				[](auto &item) { return item.second; },
				[&]() { return child_nodes_freeable;} );
		else
			process_sort(vector_assoc,
				[&comparator_ascending](auto &a, auto &b) { return comparator_ascending(a.second, b.second); },
				[&comparator_descending](auto &a, auto &b) { return comparator_descending(a.second, b.second); },
				[](auto &item) { return item.second; },
				[&]() {
					return child_nodes_freeable
					&& !comparator_ascending.DidAnyComparisonHaveExecutionSideEffects()
					&& !comparator_descending.DidAnyComparisonHaveExecutionSideEffects();
				});

		assoc_mcn = std::move(vector_assoc);
	}
	else
	{
		auto &list_ocn = list->GetOrderedChildNodesReference();

		if(function_type == ENT_BOOL)
			process_sort(list_ocn,
				EvaluableNode::IsStrictlyLessThan,
				EvaluableNode::IsStrictlyGreaterThan,
				[](auto &item) { return item; },
				[&]() { return child_nodes_freeable;});
		else
			process_sort(list_ocn,
				[&comparator_ascending](auto &a, auto &b) { return comparator_ascending(a, b); },
				[&comparator_descending](auto &a, auto &b) { return comparator_descending(a, b); },
				[](auto &item) { return item; },
				[&]() {
					return child_nodes_freeable
						&& !comparator_ascending.DidAnyComparisonHaveExecutionSideEffects()
						&& !comparator_descending.DidAnyComparisonHaveExecutionSideEffects();
				});
	}

	evaluableNodeManager->FreeNode(reference_list);
	return list;
}

static OpcodeInitializer _ENT_CURRENT_INDEX(ENT_CURRENT_INDEX, &Interpreter::InterpretNode_ENT_CURRENT_INDEX, []() {
	OpcodeDetails d;
	d.parameters = OpcodeDetails::ParameterSchema{
		OpcodeDetails::ParameterGroup({"stack_distance", OpcodeDetails::DataType::NUMBER, true})
	};
	d.returns = OpcodeDetails::DataType::ANY_BASIC;
	d.description = R"(Evaluates to the index of the current node being iterated on within the current target.  If `stack_distance` is specified, it climbs back up the target stack that many levels.)";
	d.examples = MakeAmalgamExamples({
		{R"&([0 1 2 3 (current_index) 5])&", R"([0 1 2 3 4 5])"},
		{R"&([
	0
	1
	[
		0
		1
		2
		3
		(current_index 1)
		4
	]
])&", R"([
	0
	1
	[0 1 2 3 2 4]
])"}
		});
	d.retrievesData = true;
	d.valueNewness = OpcodeDetails::OpcodeReturnNewnessType::NEW;
	d.frequencyPer10000Opcodes = 31.0;
	d.opcodeGroup = _opcode_group;
	return d;
});

EvaluableNodeReference Interpreter::InterpretNode_ENT_CURRENT_INDEX(EvaluableNode *en, EvaluableNodeRequestedValueTypes immediate_result)
{
	auto &ocn = en->GetOrderedChildNodesReference();

	size_t depth = 0;
	if(ocn.size() > 0)
	{
		double value = InterpretNodeIntoNumberValue(ocn[0]);
		if(value >= 0)
			depth = static_cast<size_t>(value);
		else [[unlikely]]
			return EvaluableNodeReference::Null();
	}

	//make sure have a large enough stack
	if(depth >= constructionStack.size()) [[unlikely]]
		return EvaluableNodeReference::Null();

	//depth is 1-based
	size_t offset = constructionStack.size() - 1 - depth;

	//build the index node to return
	EvaluableNodeImmediateValueWithType enivwt(constructionStack[offset].index);
	if(enivwt.nodeType == ENIVT_NUMBER)
	{
		return AllocReturn(enivwt.nodeValue.number, immediate_result);
	}
	else if(enivwt.nodeType == ENIVT_STRING_ID)
	{
		if(immediate_result.AnyPrimitiveImmediateType())
		{
			if(immediate_result.Allows(EvaluableNodeRequestedValueTypes::Type::STRING_ID) ||
				immediate_result.Allows(EvaluableNodeRequestedValueTypes::Type::EXISTING_STRING_ID))
			{
				if(!EvaluableNodeParsing::DoesStringIdNeedUnparsingToKey(enivwt.nodeValue.stringID))
					return EvaluableNodeReference(enivwt.nodeValue.stringID);
			}

			if(immediate_result.Allows(EvaluableNodeRequestedValueTypes::Type::NUMBER))
			{
				double value = EvaluableNodeParsing::ParseNumberFromKeyStringId(enivwt.nodeValue.stringID);
				//only return the number if it actually parses to a number
				if(!FastIsNaN(value))
					return EvaluableNodeReference(value);
			}

			if(immediate_result.Allows(EvaluableNodeRequestedValueTypes::Type::BOOL))
			{
				if(enivwt.nodeValue.stringID == StringManipulation::trueKeyString)
					return EvaluableNodeReference(true);
				if(enivwt.nodeValue.stringID == StringManipulation::falseKeyString)
					return EvaluableNodeReference(false);
			}

			if(immediate_result.Allows(EvaluableNodeRequestedValueTypes::Type::NULL_VALUE))
			{
				if(enivwt.nodeValue.stringID == StringManipulation::nullKeyString)
					return EvaluableNodeReference::Null();
			}
		}

		return EvaluableNodeParsing::ParseFromKeyStringId(enivwt.nodeValue.stringID, evaluableNodeManager);
	}
	else
	{
		return EvaluableNodeReference::Null();
	}
}

static OpcodeInitializer _ENT_CURRENT_VALUE(ENT_CURRENT_VALUE, &Interpreter::InterpretNode_ENT_CURRENT_VALUE, []() {
	OpcodeDetails d;
	d.parameters = OpcodeDetails::ParameterSchema{
		OpcodeDetails::ParameterGroup({"stack_distance", OpcodeDetails::DataType::NUMBER, true})
	};
	d.returns = OpcodeDetails::DataType::ANY_BASIC;
	d.description = R"(Evaluates to the current node being iterated on within the current target.  If `stack_distance` is specified, it climbs back up the target stack that many levels.)";
	d.examples = MakeAmalgamExamples({
		{R"&((map
	(lambda
		(* 2 (current_value))
	)
	(range 0 4)
))&", R"([0 2 4 6 8])"},
		});
	d.retrievesData = true;
	d.valueNewness = OpcodeDetails::OpcodeReturnNewnessType::EXISTING;
	d.frequencyPer10000Opcodes = 77.0;
	d.opcodeGroup = _opcode_group;
	return d;
});

EvaluableNodeReference Interpreter::InterpretNode_ENT_CURRENT_VALUE(EvaluableNode *en, EvaluableNodeRequestedValueTypes immediate_result)
{
	auto &ocn = en->GetOrderedChildNodesReference();

	size_t depth = 0;
	if(ocn.size() > 0)
	{
		double value = InterpretNodeIntoNumberValue(ocn[0]);
		if(value >= 0)
			depth = static_cast<size_t>(value);
		else [[unlikely]]
			return EvaluableNodeReference::Null();
	}

	//make sure have a large enough stack
	if(depth >= constructionStack.size()) [[unlikely]]
		return EvaluableNodeReference::Null();

	size_t offset = constructionStack.size() - 1 - depth;
	return EvaluableNodeReference(constructionStack[offset].currentValue, false);
}

static OpcodeInitializer _ENT_PREVIOUS_RESULT(ENT_PREVIOUS_RESULT, &Interpreter::InterpretNode_ENT_PREVIOUS_RESULT, []() {
	OpcodeDetails d;
	d.parameters = OpcodeDetails::ParameterSchema{
		OpcodeDetails::ParameterGroup({"stack_distance", OpcodeDetails::DataType::NUMBER, true}),
		OpcodeDetails::ParameterGroup({"copy", OpcodeDetails::DataType::BOOL, true})
	};
	d.returns = OpcodeDetails::DataType::ANY_BASIC;
	d.description = R"(Evaluates to the resulting node of the previous iteration for applicable opcodes. If `stack_distance` is specified, it climbs back up the target stack that many levels.  If `copy` is true, which is false by default, then a copy of the resulting node of the previous iteration is returned, otherwise the result of the previous iteration is returned directly and consumed.)";
	d.examples = MakeAmalgamExamples({
		{R"&((while
	(< (current_index) 3)
	(append (previous_result) (current_index))
))&", R"([.null 0 1 2])"},
			{R"&((while
	(< (current_index) 3)
	(if
		(= (current_index) 0)
		3
		(append
			(previous_result 0 .true)
			(previous_result 0)
			(previous_result 0)
		)
	)
))&", R"([
	3
	3
	.null
	3
	3
	.null
	.null
])"}
		});
	d.retrievesData = true;
	d.valueNewness = OpcodeDetails::OpcodeReturnNewnessType::EXISTING;
	d.hasSideEffects = true;
	d.frequencyPer10000Opcodes = 1.0;
	d.opcodeGroup = _opcode_group;
	return d;
});

EvaluableNodeReference Interpreter::InterpretNode_ENT_PREVIOUS_RESULT(EvaluableNode *en, EvaluableNodeRequestedValueTypes immediate_result)
{
	auto &ocn = en->GetOrderedChildNodesReference();

	size_t depth = 0;
	if(ocn.size() > 0)
	{
		double value = InterpretNodeIntoNumberValue(ocn[0]);
		if(value >= 0)
			depth = static_cast<size_t>(value);
		else [[unlikely]]
			return EvaluableNodeReference::Null();
	}

	bool make_copy = false;
	if(ocn.size() > 1)
		//defaults to false if ENT_NULL
		make_copy = InterpretNodeIntoBoolValue(ocn[1]);

	//make sure have a large enough stack
	if(depth >= constructionStack.size()) [[unlikely]]
		return EvaluableNodeReference::Null();

	if(make_copy)
		return CopyPreviousResultInConstructionStack(depth);
	else
		return GetAndClearPreviousResultInConstructionStack(depth);
}
