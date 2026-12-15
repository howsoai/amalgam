#pragma once

//project headers:
#include "EvaluableNode.h"
#include "EvaluableNodeManagement.h"

//system headers:
#include <algorithm>
#include <string>
#include <string_view>
#include <vector>

namespace EvaluableNodeParsing
{
	//string to be appended after Unparse calls when the first one is called with first_of_transactional_unparse
	static inline const std::string transactionTermination = ")";

	//prefix used in the comments when attributing sources to EvaluableNodes
	static inline const std::string sourceCommentPrefix = "src: ";

	class Parser
	{
	public:

		//buffers that are shared across nested parsers when amalgam files are loaded inline
		struct Buffers
		{
			std::vector<EvaluableNode *> preevaluationReferences;
			EvaluableNode::ReferenceAssocType parentNodes;
		};

		Parser(std::string_view code_string, EvaluableNodeManager *enm, bool transactional_parse,
			std::string *original_source, bool debug_sources, bool allow_file_loading,
			Parser *parent_parser, Buffers *buffers);

		//like Parse, but applies on the current object and only returns the first node
		std::tuple<EvaluableNodeReference, std::vector<std::string>, size_t> ParseFirstNode();

		//intended to be called after ParseFirstNode, returns the next transaction block
		std::tuple<EvaluableNodeReference, std::vector<std::string>, size_t> ParseNextTransactionalBlock();

		//returns true if at the end of the file
		inline bool ParsedAllTransactionalBlocks()
		{
			return (pos + 1 >= code.size());
		}

		//Parses the next block of code and returns the top node
		EvaluableNode *ParseCode(bool parsing_assoc_key = false);

		//resolves any nodes that require preevaluation (such as assocs or circular references)
		void PreevaluateNodes(EvaluableNode *&top_node);

		//returns the results for the top_node with a move (no copy)
		inline std::tuple<EvaluableNodeReference, std::vector<std::string>, size_t, bool>
			ExtractResults(EvaluableNode *top_node)
		{
			return std::make_tuple(EvaluableNodeReference(top_node, true),
				std::move(warnings), charOffsetStartOfLastCompletedCode, codeComplete);
		}

	protected:

		//Skips whitespace and accumulates any attributes (e.g., labels, comments) on to target
		void SkipWhitespaceAndAccumulateAttributes(EvaluableNode *target);

		//Parses until the end of the quoted string, updating the position and returns the string with interpreted characters
		std::string ParseString();

		//Skips non-whitespace, non-parenthesis, and non-label markers, non-comment begin, etc.
		// if allow_leading_label_marks is true, then it will not end on label marks (#) at the beginning of the string
		void SkipToEndOfIdentifier(bool allow_leading_label_marks = false);

		//Advances position and returns the current identifier
		// if allow_leading_label_marks is true, then it will not end on label marks (#) at the beginning of the string
		std::string GetNextIdentifier(bool allow_leading_label_marks = false);

		//Returns a EvaluableNode containing the next token, null if none left in current context
		// parent_node is primarily to check for errors or warnings
		EvaluableNode *GetNextToken(EvaluableNode *parent_node, bool parsing_assoc_key = false);

		//deallocates the current node in case there is an early exit or error
		void FreeNode(EvaluableNode *node);

		inline size_t GetCurrentLineNumber()
		{
			return lineNumber + 1;
		}

		inline size_t GetCurrentCharacterNumberInLine()
		{
			std::string_view line_to_opcode(code.data() + lineStartPos, pos - lineStartPos);
			size_t char_number = StringManipulation::GetNumUTF8Characters(line_to_opcode);
			return char_number + 1;
		}

		//appends the warning string on to warnings
		inline void EmitWarning(std::string warning)
		{
			std::string combined = "Warning: " + warning
				+ " at line " + StringManipulation::NumberToString(GetCurrentLineNumber())
				+ ", column " + StringManipulation::NumberToString(GetCurrentCharacterNumberInLine());

			if(!originalSource.empty())
				combined += " of " + originalSource;

			warnings.emplace_back(combined);
		}

		//given a path starting at path's parent, parses the path and returns the target location
		EvaluableNode *GetNodeFromRelativeCodePath(EvaluableNode *path);

		//string of the code currently being parsed
		std::string_view code;

		//Position of the code currently being parsed
		size_t pos;

		//Current line number
		size_t lineNumber;

		//Position at the start of the current line
		size_t lineStartPos;

		//number of currently open parenthesis
		int64_t numOpenParenthesis;

		//Original source (e.g., file if applicable)
		std::string originalSource;

		//contains a list of nodes files that need to be preevaluated
		std::vector<EvaluableNode *> preevaluationNodes;

		//contains a list of nodes that reference other nodes that need to be preevaluated
		std::vector<EvaluableNode *> *preevaluationReferences;

		//any warnings from parsing
		std::vector<std::string> warnings;

		//parentNodes contains each reference as the key and the parent as the value
		EvaluableNode::ReferenceAssocType *parentNodes;

		EvaluableNodeManager *evaluableNodeManager;

		//offset of the last code that was properly completed
		size_t charOffsetStartOfLastCompletedCode;

		Parser *parentParser;

		//if true, will prepend debug sources to node comments
		bool debugSources;

		//if true, will allow loading of files
		bool allowFileLoading;

		//if true, then it will ignore any incomplete or erroneous opcodes except the outermost one
		bool transactionalParse;

		//set to true if the code is complete, that is, all parenthesis match
		bool codeComplete;
	};

	//data passed down through recursion with Unparser
	class Unparser
	{
	public:
		inline Unparser(EvaluableNode *tree, bool emit_attributes, bool sort_keys,
			bool first_of_transactional_unparse, size_t max_length)
			: topNode(tree), maxLength(max_length), emitAttributes(emit_attributes), sortKeys(sort_keys), transaction(first_of_transactional_unparse),
			cycleFree(true), preevaluationNeeded(false)
		{
			//if the top node needs cycle checks, then need to check all nodes in case there are
			// multiple ways to get to one
			cycleFree = (tree == nullptr || !tree->GetNeedCycleCheck());
		}

		//appends to the string s that represents the code tree
		//if expanded_whitespace, then it will add whitespace as appropriate to make it pretty
		// each line is additionally indented by the number of spaces specified
		// if need_initial_indent is true, then it will perform an indentation before generating the first code,
		// otherwise, will assume the indentation is already where it should be
		void Unparse(EvaluableNode *tree, EvaluableNode *parent, bool expanded_whitespace,
			size_t indentation_depth, bool need_initial_indent);

		//returns the result string with a move (no copy)
		inline std::string ExtractResult()
		{
			return std::move(result);
		}

	protected:
		//returns code that will get from location a to b.
		EvaluableNode *GetCodeForPathToSharedNodeFromParentAToParentB(EvaluableNodeManager &enm,
			EvaluableNode *shared_node, EvaluableNode *a_parent, EvaluableNode *b_parent);

		//Prints out all comments for the respective node
		void AppendComments(EvaluableNode *n, size_t indentation_depth, bool pretty);

		//Prints out all annotations for the respective node
		void AppendAnnotations(EvaluableNode *n, size_t indentation_depth, bool pretty);

		//Prints out key and its associated node n
		void AppendAssocKeyValuePair(StringInternPool::StringID key_sid, EvaluableNode *n, EvaluableNode *parent,
			bool expanded_whitespace, size_t indentation_depth, bool need_initial_space);

		//result string
		std::string result;

		//parentNodes contains each reference as the key and the parent as the value
		EvaluableNode::ReferenceAssocType parentNodes;

		//top node of what is being unparsed
		EvaluableNode *topNode;

		//maximum string length
		size_t maxLength;

		//if true, then emit comments, labels, concurrency, preevaluations, etc.
		bool emitAttributes;

		//if true, then it will perform a sort on all unordered nodes
		bool sortKeys;

		//if true, then transaction unparsing
		bool transaction;

		//if true, then the tree is cycle free and don't need to keep track of potential circular references
		bool cycleFree;

		//if true, then should be marked for preevaluation
		bool preevaluationNeeded;		
	};

	//Parses the code string and returns:
	// 1) a tree of EvaluableNodeReference that represents the code,
	// 2) warning strings,
	// 3) the offset of any error, or larger than the length of code_string if no errors
	//if transactional_parse is true, then it will ignore any incomplete or erroneous opcodes except the outermost one
	//if original_source is a valid string, it will emit any warnings to stderr
	//if debug_sources is true, it will prepend each node with a comment indicating original source
	//if allow_file_loading is true, it will allow the use of the prepended load opcode
	std::tuple<EvaluableNodeReference, std::vector<std::string>, size_t, bool>
		Parse(std::string_view code_string, EvaluableNodeManager *enm,
		bool transactional_parse = false, std::string *original_source = nullptr,
			bool debug_sources = false, bool allow_file_loading = false, Parser *parent_parser = nullptr);

	//Returns a string that represents the tree
	// if expanded_whitespace, will emit additional whitespace to make it easier to read
	// if emit_attributes, then it will emit comments, labels, concurrency, preevaluations, etc.;
	//   if emit_attributes is false, then it will only emit values
	// if sort_keys, then it will perform a sort on all unordered nodes
	// if first_of_transactional_unparse, it will not emit the final closing parenthesis or appropriate other character
	// starting_indentation indicates where it will start, in case there was other code prior to which it is being concatenated
	// if the string grows to length larger than max_length, it will be truncated
	std::string Unparse(EvaluableNode *tree,
		bool expanded_whitespace = true, bool emit_attributes = true, bool sort_keys = false,
		bool first_of_transactional_unparse = false, size_t starting_indendation = 0,
		size_t max_length = std::numeric_limits<size_t>::max());

	//transforms the code_string into evaluable nodes
	EvaluableNodeReference ParseFromKeyString(std::string &code_string, EvaluableNodeManager *enm);

	//transforms the code_string_id into evaluable nodes
	EvaluableNodeReference ParseFromKeyStringId(StringInternPool::StringID code_string_id, EvaluableNodeManager *enm);

	//transforms the code_string_id into a StringId with reference
	StringInternPool::StringID ParseFromKeyStringIdToStringIdWithReference(StringInternPool::StringID code_string_id);

	//transforms the code_string_id into a number
	double ParseNumberFromKeyStringId(StringInternPool::StringID code_string_id);

	//transforms tree into a string value that will match if the evaluable node trees match
	std::string UnparseToKeyString(EvaluableNode *tree);

	//like UnparseToKeyString, but for numbers only
	template<typename NumberType>
	inline std::string UnparseNumberToKeyString(NumberType number)
	{
		std::string unparsed = StringManipulation::NumberToString(number);

		//need to insert a \0 this way, otherwise certain string methods will skip the null terminator
		std::string str;
		str.assign(1, '\0');
		str.insert(1, unparsed.data(), unparsed.size());
		return str;
	}

	//returns true if string needs to be run through UnparseStringToKeyString
	static inline bool DoesStringNeedUnparsingToKey(std::string_view s)
	{
		if(s.size() == 0 || s[0] != '\0')
			return false;

		return true;
	}

	//returns true if string id needs to be run through UnparseStringToKeyString
	static inline bool DoesStringIdNeedUnparsingToKey(const StringInternPool::StringID sid)
	{
		if(sid == string_intern_pool.NOT_A_STRING_ID)
			return true;

		return DoesStringNeedUnparsingToKey(string_intern_pool.GetStringViewFromID(sid));
	}

	//returns a std::string_view representing the portion of a key that needs parsing
	// should only be called on the sid if DoesStringIdNeedUnparsingToKey() returns true
	static inline std::string_view GetUnparseStringFromKey(const StringInternPool::StringID &sid)
	{
		if(sid == string_intern_pool.NOT_A_STRING_ID)
			return std::string_view(".null");
		auto sv = string_intern_pool.GetStringViewFromID(sid);
		return std::string_view(sv.data() + 1, sv.size() - 1);
	}
};
