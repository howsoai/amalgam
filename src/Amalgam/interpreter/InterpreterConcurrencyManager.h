#pragma once
//project headers:
#include "Interpreter.h"

#ifdef MULTITHREAD_SUPPORT

//base class to be able to compare pointers and store common data and methods
class InterpreterConcurrencyManagerBase
{
public:

	inline InterpreterConcurrencyManagerBase(Interpreter *parent_interpreter)
		: parentInterpreter(parent_interpreter), resultsSideEffect(false)
	{
		//since each thread has a copy of the constructionStack, it's possible that more than one of the threads
		//obtains previous_results, so they must all be marked as not unique
		parentInterpreter->RemoveUniquenessFromPreviousResultsInConstructionStack();

		//advance random number stream so child tasks have unique random streams
		randSeed = parentInterpreter->randomStream.RandUInt64();

		//need to create a mutex for all interpreters that will be called
		previousScopeStackMutex = std::exchange(parentInterpreter->scopeStackMutex, &scopeStackMutex);
	}

	//reuses the reusable lock if possible, otherwise initializes the lock
	inline void InitializeReusableLock(Interpreter &interpreter)
	{
		if(Interpreter::reusableReadLock.owns_lock())
		{
			if(this == Interpreter::reusableReadLockConcurrencyManager)
			{
				interpreter.memoryModificationLock = std::move(Interpreter::reusableReadLock);
				Interpreter::reusableReadLockConcurrencyManager = nullptr;
				return;
			}

			//this should not happen
			assert(false);
		}

		//can't reuse the lock
		interpreter.memoryModificationLock = Concurrency::ReadLock(
			parentInterpreter->evaluableNodeManager->GetMemoryModificationMutex());
		Interpreter::reusableReadLockConcurrencyManager = nullptr;
	}

	//lets the next task for this thread reuse the lock without having to unlock
	inline void ReleaseReusableLock(Interpreter &interpreter)
	{
		Interpreter::reusableReadLock = std::move(interpreter.memoryModificationLock);
		Interpreter::reusableReadLockConcurrencyManager = this;
	}

	//returns true if any writes occurred
	inline bool HadSideEffects()
	{
		return resultsSideEffect;
	}

protected:

	//the parent and children borrow this mutex until the synchronous join
	Concurrency::SingleMutex scopeStackMutex;
	Concurrency::SingleMutex *previousScopeStackMutex;

	//interpreter that is running all the concurrent interpreters
	Interpreter *parentInterpreter;

	//seed to use across the interpreters
	uint64_t randSeed;

	//if true, indicates there was a side effect
	std::atomic_bool resultsSideEffect;
};

//InterpreterConcurrencyManagerBase with templated tasks
template<size_t TaskBufferSize>
class InterpreterConcurrencyManagerTasks : public InterpreterConcurrencyManagerBase
{
public:

	inline InterpreterConcurrencyManagerTasks(Interpreter *parent_interpreter, size_t num_tasks)
		: InterpreterConcurrencyManagerBase(parent_interpreter)
	{
		tasks.reserve(num_tasks);
	}

	//ends concurrency from all interpreters and waits for them to finish
	inline void CompleteConcurrentExecution()
	{
		//allow other threads to perform garbage collection
		parentInterpreter->memoryModificationLock.unlock();
		Concurrency::RunInterpreterTasks(std::move(tasks),
			[this]() {
				if(this == Interpreter::reusableReadLockConcurrencyManager)
				{
					if(Interpreter::reusableReadLock.owns_lock())
						Interpreter::reusableReadLock.unlock();
					Interpreter::reusableReadLockConcurrencyManager = nullptr;
				}
			});

		parentInterpreter->memoryModificationLock.lock();

		//release scope stack mutex
		parentInterpreter->scopeStackMutex = previousScopeStackMutex;

		//propagate side effects back up
		if(resultsSideEffect)
			parentInterpreter->SetSideEffectsFlags();
	}

protected:
	//concurrent tasks to be completed
	std::vector<Concurrency::FixedSizeTask<TaskBufferSize, false>> tasks;
};

//class to manage the data for concurrent execution by an interpreter with a construction stack
// but without storing the results
//has one parameter the size of two size_t's
static constexpr size_t taskBufferSizeConstructionStackWithoutResults = 5 * sizeof(size_t);
class InterpreterConcurrencyManagerConstructionStackWithoutResults
	: public InterpreterConcurrencyManagerTasks<taskBufferSizeConstructionStackWithoutResults>
{
public:
	using InterpreterConcurrencyManagerTasks<taskBufferSizeConstructionStackWithoutResults>::tasks;
	using InterpreterConcurrencyManagerTasks<taskBufferSizeConstructionStackWithoutResults>::parentInterpreter;
	using InterpreterConcurrencyManagerTasks<taskBufferSizeConstructionStackWithoutResults>::randSeed;
	using InterpreterConcurrencyManagerTasks<taskBufferSizeConstructionStackWithoutResults>::resultsSideEffect;
	using InterpreterConcurrencyManagerTasks<taskBufferSizeConstructionStackWithoutResults>::InitializeReusableLock;
	using InterpreterConcurrencyManagerTasks<taskBufferSizeConstructionStackWithoutResults>::ReleaseReusableLock;

	//constructs the concurrency manager.  Assumes parent_interpreter is NOT null
	InterpreterConcurrencyManagerConstructionStackWithoutResults(Interpreter *parent_interpreter, size_t num_tasks,
		EvaluableNode *_function)
		: InterpreterConcurrencyManagerTasks<taskBufferSizeConstructionStackWithoutResults>(
			parent_interpreter, num_tasks), function(_function)
	{ }

	//like the previous definition of AddTask,
	//but without keeping results or building a target
	void AddTask(EvaluableNodeImmediateValueWithType current_index, EvaluableNode *current_value)
	{
		size_t task_index = tasks.size();
		tasks.emplace_back(
			[this, task_index, current_index, current_value]
		{
			auto rand_seed = RandomStream::CreateOtherStreamViaSeedAndIndex(randSeed, task_index);

			Interpreter interpreter(parentInterpreter->evaluableNodeManager, rand_seed,
				parentInterpreter->writeListeners, parentInterpreter->printListener,
				parentInterpreter->interpreterConstraints, parentInterpreter->curEntity, parentInterpreter);

			InitializeReusableLock(interpreter);

			//build new construction stack
			std::vector<ConstructionStackEntry> construction_stack(parentInterpreter->constructionStack);
			construction_stack.emplace_back(nullptr, &Interpreter::_null_reference, current_index, current_value, EvaluableNodeReference::Null());

			//make a new copy of the opcode stack
			std::vector<EvaluableNode *> opcode_stack = parentInterpreter->opcodeStackNodes;

			auto result = interpreter.ExecuteNode(function, nullptr, &opcode_stack, &construction_stack,
				EvaluableNodeRequestedValueTypes::Type::NULL_VALUE, false);

			interpreter.PopConstructionContextAndGetExecutionSideEffectFlag();
			parentInterpreter->evaluableNodeManager->FreeNodeTreeIfPossible(result);

			ReleaseReusableLock(interpreter);
		}
		);
	}

protected:
	//node to execute
	EvaluableNode *function;
};

//class to manage the data for concurrent execution by an interpreter with a construction stack
//has one parameter the size of two size_t's
static constexpr size_t taskBufferSizeConstructionStackWithResults = 7 * sizeof(size_t);
class InterpreterConcurrencyManagerConstructionStackWithResults
	: public InterpreterConcurrencyManagerTasks<taskBufferSizeConstructionStackWithResults>
{
public:
	using InterpreterConcurrencyManagerTasks<taskBufferSizeConstructionStackWithResults>::tasks;
	using InterpreterConcurrencyManagerTasks<taskBufferSizeConstructionStackWithResults>::parentInterpreter;
	using InterpreterConcurrencyManagerTasks<taskBufferSizeConstructionStackWithResults>::randSeed;
	using InterpreterConcurrencyManagerTasks<taskBufferSizeConstructionStackWithResults>::resultsSideEffect;
	using InterpreterConcurrencyManagerTasks<taskBufferSizeConstructionStackWithResults>::InitializeReusableLock;
	using InterpreterConcurrencyManagerTasks<taskBufferSizeConstructionStackWithResults>::ReleaseReusableLock;

	//constructs the concurrency manager.  Assumes parent_interpreter is NOT null
	InterpreterConcurrencyManagerConstructionStackWithResults(Interpreter *parent_interpreter, size_t num_tasks,
		EvaluableNode *target_origin_node, EvaluableNodeReference *target_node,
		EvaluableNodeRequestedValueTypes immediate_results = EvaluableNodeRequestedValueTypes::Type::NULL_VALUE)
		: InterpreterConcurrencyManagerTasks<taskBufferSizeConstructionStackWithResults>(parent_interpreter, num_tasks)
	{
		targetOriginNode = target_origin_node;
		targetNode = target_node;
		requestedImmediateResultsType = immediate_results;
		resultsUnique = true;
		resultsUniqueUnreferencedTopNode = true;
		resultsNeedCycleCheck = false;
		resultsIdempotent = true;

		curNumTasksAdded = 0;

		//create space to store all of these nodes on the stack, but won't copy these over to the other interpreters
		resultsSaver = parent_interpreter->CreateOpcodeStackStateSaver();
		resultsSaverFirstTaskOffset = resultsSaver.GetIndexOfFirstElement();
		resultsSaver.ReserveNodes(num_tasks);
	}

	//Adds a child task to the runtime group that needs a construction stack, using the relative interpreter
	// executes node_to_execute with the following parameters matching those of pushing on the construction stack
	// will allocate an appropriate node matching the type of current_index
	//result is set to the result of the task
	template<typename EvaluableNodeRefType>
	void AddTask(EvaluableNode *node_to_execute,
		EvaluableNodeImmediateValueWithType current_index,
		EvaluableNode *current_value,
		EvaluableNodeRefType &result)
	{
		size_t task_index = curNumTasksAdded++;

		//must keep InterpreterConcurrencyManagerTaskBufferSizes::StackWithResults up to date with the
		// number of params of the following lambda
		tasks.emplace_back(
			[this, task_index, node_to_execute, current_index, current_value, &result]
		{
			auto rand_seed = RandomStream::CreateOtherStreamViaSeedAndIndex(randSeed, task_index);

			Interpreter interpreter(parentInterpreter->evaluableNodeManager, rand_seed,
				parentInterpreter->writeListeners, parentInterpreter->printListener,
				parentInterpreter->interpreterConstraints, parentInterpreter->curEntity, parentInterpreter);

			InitializeReusableLock(interpreter);

			//build new construction stack
			std::vector<ConstructionStackEntry> construction_stack(parentInterpreter->constructionStack);
			construction_stack.emplace_back(targetOriginNode, targetNode, current_index, current_value, EvaluableNodeReference::Null());

			std::vector<EvaluableNode *> opcode_stack(begin(parentInterpreter->opcodeStackNodes),
				begin(parentInterpreter->opcodeStackNodes) + resultsSaverFirstTaskOffset);

			auto result_ref = interpreter.ExecuteNode(node_to_execute,
				nullptr, &opcode_stack, &construction_stack, EvaluableNodeRequestedValueTypes::Type::EVALUABLE_NODE, false);

			if(interpreter.PopConstructionContextAndGetExecutionSideEffectFlag())
			{
				resultsSideEffect = true;
				resultsUnique = false;
				resultsUniqueUnreferencedTopNode = false;
			}

			if(result_ref.unique)
			{
				if(result_ref.GetNeedCycleCheck())
					resultsNeedCycleCheck = true;
			}
			else
			{
				resultsUnique = false;
				resultsNeedCycleCheck = true;
			}

			if(!result_ref.GetIsIdempotent())
				resultsIdempotent = false;

			result = result_ref;
			resultsSaver.SetStackElement(resultsSaverFirstTaskOffset + task_index, result);

			ReleaseReusableLock(interpreter);
		}
		);
	}

	//updates the aggregated result reference's properties based on all of the child nodes
	inline void UpdateResultEvaluableNodePropertiesBasedOnNewChildNodes(EvaluableNodeReference &new_result)
	{
		if(!resultsUnique)
			new_result.unique = false;

		if(!resultsUniqueUnreferencedTopNode)
			new_result.uniqueUnreferencedTopNode = false;

		new_result.SetNeedCycleCheck(resultsNeedCycleCheck);

		if(!resultsIdempotent)
			new_result.SetIsIdempotent(false);
	}

protected:

	EvaluableNode *targetOriginNode;

	EvaluableNodeReference *targetNode;

	EvaluableNodeRequestedValueTypes requestedImmediateResultsType;

	//structure to keep track of the stack to prevent results from being garbage collected
	EvaluableNodeStackStateSaver resultsSaver;

	//if true, indicates all results are unique
	std::atomic_bool resultsUnique;

	//if true, indicates the result top node is unique
	std::atomic_bool resultsUniqueUnreferencedTopNode;

	//if false, indicates all results are cycle free
	std::atomic_bool resultsNeedCycleCheck;

	//if true, indicates all results are idempotent
	std::atomic_bool resultsIdempotent;

	//offset for the first task in resultsSaver, up to numTasks
	//uses current location and and counts upward
	size_t resultsSaverFirstTaskOffset;

	//number of tasks added so far
	size_t curNumTasksAdded;
};

//class to manage the data for concurrent execution by an interpreter that does not need a construction stack
//has one parameter the size of two size_t's
static constexpr size_t taskBufferSizeNoConstructionStack = 2 * sizeof(size_t);
class InterpreterConcurrencyManagerNoConstructionStack
	: public InterpreterConcurrencyManagerTasks<taskBufferSizeNoConstructionStack>
{
public:
	using InterpreterConcurrencyManagerTasks<taskBufferSizeNoConstructionStack>::tasks;
	using InterpreterConcurrencyManagerTasks<taskBufferSizeNoConstructionStack>::parentInterpreter;
	using InterpreterConcurrencyManagerTasks<taskBufferSizeNoConstructionStack>::randSeed;
	using InterpreterConcurrencyManagerTasks<taskBufferSizeNoConstructionStack>::resultsSideEffect;
	using InterpreterConcurrencyManagerTasks<taskBufferSizeNoConstructionStack>::InitializeReusableLock;
	using InterpreterConcurrencyManagerTasks<taskBufferSizeNoConstructionStack>::ReleaseReusableLock;

	//constructs the concurrency manager.  Assumes parent_interpreter is NOT null
	InterpreterConcurrencyManagerNoConstructionStack(Interpreter *parent_interpreter,
		EvaluableNode::OrderedType &_nodes, std::vector<EvaluableNodeReference> &_results,
		EvaluableNodeRequestedValueTypes immediate_results)
		: InterpreterConcurrencyManagerTasks<taskBufferSizeNoConstructionStack>(
			parent_interpreter, _nodes.size()),
		nodes(_nodes), results(_results), requestedImmediateResultsType(immediate_results)
	{
		//create space to store all of these nodes on the stack, but won't copy these over to the other interpreters
		resultsSaver = parent_interpreter->CreateOpcodeStackStateSaver();
		resultsSaverFirstTaskOffset = resultsSaver.GetIndexOfFirstElement();
		resultsSaver.ReserveNodes(nodes.size());
	}

	//executes all of the tasks in the manager
	void ExecuteTasks()
	{
		results.resize(nodes.size());
		for(size_t task_index = 0; task_index < nodes.size(); task_index++)
		{
			tasks.emplace_back(
				[this, task_index]
			{
				auto rand_seed = RandomStream::CreateOtherStreamViaSeedAndIndex(randSeed, task_index);

				Interpreter interpreter(parentInterpreter->evaluableNodeManager, rand_seed,
					parentInterpreter->writeListeners, parentInterpreter->printListener,
					parentInterpreter->interpreterConstraints, parentInterpreter->curEntity, parentInterpreter);

				InitializeReusableLock(interpreter);

				std::vector<EvaluableNode *> opcode_stack(begin(parentInterpreter->opcodeStackNodes),
					begin(parentInterpreter->opcodeStackNodes) + resultsSaverFirstTaskOffset);

				std::vector<ConstructionStackEntry> construction_stack(parentInterpreter->constructionStack);

				EvaluableNodeReference &result_ref = results[task_index];

				result_ref = interpreter.ExecuteNode(nodes[task_index], nullptr, &opcode_stack,
					&construction_stack, requestedImmediateResultsType, false);

				if(interpreter.DoesConstructionStackHaveExecutionSideEffects())
					resultsSideEffect = true;

				results[task_index] = result_ref;

				//only save the result if it's not immediate
				if(!result_ref.IsImmediateValue())
					resultsSaver.SetStackElement(resultsSaverFirstTaskOffset + task_index, results[task_index]);

				ReleaseReusableLock(interpreter);
			}
			);
		}

		CompleteConcurrentExecution();
	}

protected:

	EvaluableNode::OrderedType &nodes;
	std::vector<EvaluableNodeReference> &results;
	EvaluableNodeRequestedValueTypes requestedImmediateResultsType;

	//structure to keep track of the stack to prevent results from being garbage collected
	EvaluableNodeStackStateSaver resultsSaver;

	//offset for the first task in resultsSaver, up to numTasks
	//uses current location and and counts upward
	size_t resultsSaverFirstTaskOffset;
};

#endif
