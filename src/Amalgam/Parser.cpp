//project headers:
#include "AssetManager.h"
#include "EvaluableNode.h"
#include "Parser.h"
#include "StringManipulation.h"

//system headers:
#include <filesystem>

//character used for indentation
inline constexpr char indentationCharacter = '\t';

//appends a newline to s and indents the newline the required amount
static inline void AppendNewlineWithIndentation(std::string &s, size_t indentation_depth, bool pretty)
{
	if(pretty)
	{
		s.append("\r\n");
		for(size_t i = 0; i < indentation_depth; i++)
			s.push_back(indentationCharacter);
	}
	else
	{
		s.push_back(' ');
	}
}

//returns a properly backslashified string
static inline std::string Backslashify(std::string_view s)
{
	if(s.size() == 0)
		return std::string();

	//copy into string b, Backslashifying
	std::string b;
	//give it two extra characters, the worst highly likely case for needing backslashes (e.g., surrounded by quotes)
	b.reserve(s.size() + 2);
	for(auto c : s)
	{
		switch(c)
		{
		case '\0':
			b.push_back('\\');
			b.push_back('0');
			break;
		case '\\':
			b.push_back('\\');
			b.push_back('\\');
			break;
		case '"':
			b.push_back('\\');
			b.push_back('"');
			break;
		case '\t':
			b.push_back('\\');
			b.push_back('t');
			break;
		case '\n':
			b.push_back('\\');
			b.push_back('n');
			break;
		case '\r':
			b.push_back('\\');
			b.push_back('r');
			break;
		default:
			b.push_back(c);
			break;
		}
	}

	return b;
}

//returns true if the string needs to be backslashified
static inline bool NeedsBackslashify(std::string_view s)
{
	for(auto c : s)
	{
		switch(c)
		{
		case '\0':
		case '\\':
		case '"':
		case '\t':
		case '\n':
		case '\r':
			return true;

		default:
			break;
		}
	}

	return false;
}

//returns true if the string needs to be backslashified, has spaces, or has special characters
static inline bool HasCharactersBeyondIdentifier(std::string_view s, bool label = false)
{
	if(s.empty())
		return false;

	if(s[0] == '.' || s[0] == '-' || StringManipulation::IsUtf8ArabicNumerals(s[0]))
		return true;

	bool in_label_initial_hashes = label;
	for(size_t i = 0; i < s.size(); i++)
	{
		//can ignore any #'s up front
		if(in_label_initial_hashes)
		{
			if(s[i] == '#')
				continue;
			in_label_initial_hashes = false;
		}

		if(StringManipulation::IsUtf8Whitespace(s, i))
			return true;

		switch(s[i])
		{
		case '\0':
		case '\\':
		case '"':
		case '(':
		case ')':
		case '[':
		case ']':
		case '{':
		case '}':
		case '#':
		case '@':
		case ';':
			return true;

		default:
			break;
		}
	}

	return false;
}

namespace EvaluableNodeParsing
{

Parser::Parser(std::string_view code_string, EvaluableNodeManager *enm,
	bool transactional_parse, std::string *original_source,
	bool debug_sources, bool allow_file_loading, Parser *parent_parser, Buffers *buffers)
{
	code = code_string;
	pos = 0;
	lineNumber = 0;
	lineStartPos = 0;
	numOpenParenthesis = 0;

	parentParser = parent_parser;

	//grab the buffers from either parent_parser or buffers as appropriate
	if(parent_parser == nullptr)
	{
		preevaluationReferences = &buffers->preevaluationReferences;
		parentNodes = &buffers->parentNodes;
	}
	else
	{
		preevaluationReferences = parent_parser->preevaluationReferences;
		parentNodes = parent_parser->parentNodes;
	}

	if(original_source != nullptr)
	{
		//convert source to minimal absolute path
		std::filesystem::path p = *original_source;
		try
		{
			originalSource = std::filesystem::canonical(p).string();
		}
		catch(...)
		{
			//file doesn't exist, or was some other form of resource, just use original
			originalSource = *original_source;
		}
	}

	debugSources = debug_sources;
	allowFileLoading = allow_file_loading;
	evaluableNodeManager = enm;
	transactionalParse = transactional_parse;
	charOffsetStartOfLastCompletedCode = std::numeric_limits<size_t>::max();
	codeComplete = false;
}

std::tuple<EvaluableNodeReference, std::vector<std::string>, size_t> Parser::ParseFirstNode()
{
	EvaluableNode *n = GetNextToken(nullptr);

	return std::make_tuple(EvaluableNodeReference(n, true),
		std::move(warnings),
		charOffsetStartOfLastCompletedCode);
}

std::tuple<EvaluableNodeReference, std::vector<std::string>, size_t> Parser::ParseNextTransactionalBlock()
{
	preevaluationNodes.clear();
	preevaluationReferences->clear();
	parentNodes->clear();
	//since the type of parentNodes can be expensive to iterate over, reduce the size
#ifndef USE_STL_HASH_MAPS
	parentNodes->shrink_to_fit();
#endif

	EvaluableNode *top_node = ParseCode();

	PreevaluateNodes(top_node);

	return std::make_tuple(EvaluableNodeReference(top_node, true),
		std::move(warnings),
		charOffsetStartOfLastCompletedCode);
}

EvaluableNode *Parser::ParseCode(bool parsing_assoc_key)
{
	EvaluableNode *top_node = nullptr;
	EvaluableNode *cur_node = nullptr;

	//as long as code left
	while(pos < code.size())
	{
		//if at the top level node and starting to parse a new structure,
		//then all previous ones have completed and can mark this new position as a successful start
		if(top_node != nullptr && cur_node == top_node)
			charOffsetStartOfLastCompletedCode = pos;

		EvaluableNode *key_node = nullptr;
		if(EvaluableNode::IsAssociativeArray(cur_node))
		{
			key_node = ParseCode(true);
			//if end of assoc
			if(key_node == nullptr)
			{
				//nothing here at all
				if(cur_node == nullptr)
					break;

				const auto &parent = parentNodes->find(cur_node);

				//if no parent, then all finished
				if(parent == end(*parentNodes) || parent->second == nullptr)
					break;

				//jump up to the parent node
				cur_node = parent->second;
				continue;
			}
		}

		EvaluableNode *n = GetNextToken(cur_node, parsing_assoc_key);

		//early out if parsing an assoc key and the key is an immediate value
		// because don't need to parse closing parenthesis or other symbol
		if(parsing_assoc_key
				&& cur_node == nullptr
				&& n != nullptr && n->IsTerminal())
			return n;

		//if end of a list
		if(n == nullptr)
		{
			//nothing here at all
			if(cur_node == nullptr)
				break;

			//if key_node should be added to an associative array, but the node is nullptr, just add it
			if(key_node != nullptr && cur_node->IsAssociativeArray())
			{
				if((key_node->GetType() == ENT_STRING || key_node->GetType() == ENT_SYMBOL)
					&& !DoesStringNeedUnparsingToKey(key_node->GetStringView()))
				{
					StringInternPool::StringID index_sid
						= EvaluableNode::ToStringIDTakingReferenceAndClearing(key_node, true);
					cur_node->SetMappedChildNodeWithReferenceHandoff(index_sid, nullptr, true);
				}
				else
				{
					std::string s = UnparseToKeyString(key_node);
					cur_node->SetMappedChildNode(s, nullptr, true);
				}
			}

			const auto &parent = parentNodes->find(cur_node);

			//if no parent, then all finished
			if(parent == end(*parentNodes) || parent->second == nullptr)
				break;

			//jump up to the parent node
			cur_node = parent->second;
			continue;
		}
		else //got some token
		{
			//if it's the first token, then put it up top
			if(top_node == nullptr)
			{
				top_node = n;
				cur_node = n;
				continue;
			}

			if(cur_node->IsOrderedArray())
			{
				cur_node->AppendOrderedChildNode(n);
			}
			else if(cur_node->IsAssociativeArray())
			{
				//transfer any attributes from key_node to n
				if(key_node != nullptr)
				{
					if(key_node->HasComments())
					{
						std::string appended(key_node->GetCommentsString());
						if(n->HasComments())
							appended.append("\r\n");
						appended.append(n->GetCommentsString());
						n->SetCommentsString(appended);
						key_node->ClearComments();
					}

					if(key_node->HasAnnotations())
					{
						std::string appended(key_node->GetAnnotationsString());
						if(n->HasAnnotations())
							appended.append("\r\n");
						appended.append(n->GetAnnotationsString());
						n->SetAnnotationsString(appended);
						key_node->ClearAnnotations();
					}
				}

				if(EvaluableNode::IsNull(key_node)
					|| ((key_node->GetType() == ENT_STRING || key_node->GetType() == ENT_SYMBOL)
						&& !DoesStringNeedUnparsingToKey(key_node->GetStringView())))
				{
					StringInternPool::StringID index_sid
						= EvaluableNode::ToStringIDTakingReferenceAndClearing(key_node, true);

					//reset the node type but continue to accumulate any attributes
					cur_node->SetMappedChildNodeWithReferenceHandoff(index_sid, n, true);
				}
				else //need to unparse to key
				{
					std::string s = UnparseToKeyString(key_node);
					//don't free the node to make sure it doesn't get picked up as an incorrect node in parent tree

					cur_node->SetMappedChildNode(s, n, true);
				}
			}

			(*parentNodes)[n] = cur_node;

			//if it's not immediate, then descend into that part of the tree, resetting parent index counter
			if(!IsEvaluableNodeTypeTerminalNode(n->GetType()))
				cur_node = n;

			//if specifying something unusual, then assume it's just a null
			if(n->GetType() == ENT_NOT_A_BUILT_IN_TYPE)
			{
				n->SetType(ENT_NULL, false);
				EmitWarning("Invalid opcode");
			}
		}

		if(transactionalParse && warnings.size() > 0 && cur_node == top_node)
			break;
	}

	int64_t num_allowed_open_parens = 0;
	if(transactionalParse)
	{
		num_allowed_open_parens = 1;

		//if anything went wrong with the last transaction, remove it
		if(warnings.size() > 0 || numOpenParenthesis > 1)
		{
			if(EvaluableNode::IsOrderedArray(top_node))
			{
				auto &top_node_ocn = top_node->GetOrderedChildNodesReference();
				if(top_node_ocn.size() > 0)
					top_node_ocn.pop_back();
			}
			else //nothing came through correctly
			{
				top_node = nullptr;
			}
		}
	}

	if(!parsing_assoc_key)
	{
		if(numOpenParenthesis > num_allowed_open_parens) [[unlikely]]
		{
			EmitWarning(StringManipulation::NumberToString(
				static_cast<size_t>(numOpenParenthesis - num_allowed_open_parens)) + " missing closing parenthesis");
		}
		else if(numOpenParenthesis < 0) [[unlikely]]
		{
			EmitWarning(StringManipulation::NumberToString(static_cast<size_t>(-numOpenParenthesis))
				+ " extra closing parenthesis");
			codeComplete = true;
		}
		else
		{
			codeComplete = true;
		}
	}

	return top_node;
}

void Parser::PreevaluateNodes(EvaluableNode *&top_node)
{
	//only need to update flags if any nodes actually change
	bool any_nodes_changed = false;

	auto replace_node = [this, &top_node, &any_nodes_changed](EvaluableNode *node, EvaluableNode *replacement)
		{
			//find the node's parent in order to set it to target
			EvaluableNode *parent = (*parentNodes)[node];
			if(parent == nullptr)
			{
				top_node = replacement;
				return;
			}
			//update reference, but only if not top node
			//leave existing node being replaced in case there is something else referring to it
			if(replacement != nullptr && (node->GetType() == ENT_LOAD || node->GetType() == ENT_APPEND))
				(*parentNodes)[replacement] = parent;

			bool node_changed = false;

			//copy reference of target to the parent's index of the target
			if(parent->IsAssociativeArray())
			{
				for(auto &cn : parent->GetMappedChildNodesViewOnAssoc() | std::views::values)
				{
					if(cn == node)
					{
						cn = replacement;
						node_changed = true;
						break;
					}
				}
			}
			else if(parent->IsOrderedArray())
			{
				for(auto &cn : parent->GetOrderedChildNodesReference())
				{
					if(cn == node)
					{
						cn = replacement;
						node_changed = true;
						break;
					}
				}
			}

			if(node_changed)
				any_nodes_changed = true;
			else
				EmitWarning("Could not find code to preevaluate, check to see if it has been overwritten");
		};

	//evaluate loading files and route any other preevaluation node types to the appropriate queue
	std::vector<EvaluableNode *> post_eval_appends;
	for(auto &n : preevaluationNodes)
	{
		if(n == nullptr)
			continue;

		auto node_type = n->GetType();
		if(node_type == ENT_GET || node_type == ENT_TARGET)
		{
			preevaluationReferences->push_back(n);
		}
		else if(node_type == ENT_LOAD)
		{
			if(!allowFileLoading)
			{
				replace_node(n, nullptr);
				continue;
			}

			auto &ocn = n->GetOrderedChildNodes();
			if(ocn.size() == 0)
			{
				replace_node(n, nullptr);
				continue;
			}

			std::string path = EvaluableNode::ToString(ocn[0]);
			if(path.empty())
			{
				replace_node(n, nullptr);
				continue;
			}

			std::string file_type = "";
			if(ocn.size() > 1)
				file_type = EvaluableNode::ToString(ocn[1]);

			AssetManager::AssetParameters asset_params(path, file_type, false, originalSource);

			if(ocn.size() > 2)
			{
				EvaluableNode *params = ocn[2];
				if(EvaluableNode::IsAssociativeArray(params))
					asset_params.SetParams(params->GetMappedChildNodesViewOnAssoc());
			}
			asset_params.UpdateResources();

			EntityExternalInterface::LoadEntityStatus status;
			EvaluableNode *new_code = asset_manager.LoadResource(&asset_params, evaluableNodeManager, status, this);

			replace_node(n, new_code);
			continue;
		}
		else if(node_type == ENT_APPEND)
		{
			post_eval_appends.push_back(n);
		}
		else
		{
			EmitWarning("Opcode cannot be evaluated at load time");
			continue;
		}
	}

	//evaluate appends
	for(size_t post_index = post_eval_appends.size(); post_index > 0; post_index--)
	{
		EvaluableNode *append_node = post_eval_appends[post_index - 1];

		auto &ocn = append_node->GetOrderedChildNodesReference();
		if(ocn.size() == 0)
		{
			replace_node(append_node, evaluableNodeManager->AllocNode(ENT_LIST));
			continue;
		}

		EvaluableNode *result_node = evaluableNodeManager->AllocNode(ocn[0]);
		result_node->CopyMetadataFrom(append_node);

		//update parent nodes of the first node
		if(result_node->IsAssociativeArray())
		{
			for(auto cn : result_node->GetMappedChildNodesView() | std::views::values)
			{
				if(cn != nullptr)
					(*parentNodes)[cn] = result_node;
			}
		}
		else if(result_node->IsOrderedArray())
		{
			for(auto cn : result_node->GetOrderedChildNodesReference())
			{
				if(cn != nullptr)
					(*parentNodes)[cn] = result_node;
			}
		}

		//update parent nodes of subsequent nodes
		for(size_t i = 1; i < ocn.size(); i++)
		{
			if(EvaluableNode::IsNull(ocn[i]))
				continue;

			if(ocn[i]->IsAssociativeArray())
			{
				if(!result_node->IsAssociativeArray())
					result_node->ConvertListToNumberedAssoc();

				auto append_mcn = ocn[i]->GetMappedChildNodesView();
				for(auto cn : append_mcn | std::views::values)
				{
					if(cn != nullptr)
						(*parentNodes)[cn] = result_node;
				}

				result_node->AppendMappedChildNodes(append_mcn);
			}
			else if(ocn[i]->IsTerminal())
			{
				if(result_node->IsOrderedArray())
					result_node->AppendOrderedChildNode(ocn[i]);

				if(ocn[i] != nullptr)
					(*parentNodes)[ocn[i]] = result_node;
			}
			else //ocn[i] is ordered
			{
				auto &append_ocn = ocn[i]->GetOrderedChildNodesReference();
				for(auto cn : append_ocn)
				{
					if(cn != nullptr)
						(*parentNodes)[cn] = result_node;
				}

				result_node->AppendOrderedChildNodes(ocn[i]->GetOrderedChildNodesReference());
			}
		}

		replace_node(append_node, result_node);
	}

	//only the parent-most parser should replace references and update flags
	if(parentParser == nullptr)
	{
		for(auto &n : *preevaluationReferences)
		{
			if(n == nullptr)
				continue;

			EvaluableNode *target = GetNodeFromRelativeCodePath(n);
			if(target == nullptr) [[unlikely]]
				EmitWarning("Could not resolve location, using null instead");

			replace_node(n, target);
		}

		if(any_nodes_changed)
		{
			EvaluableNodeManager::UpdateFlagsForNodeTree(top_node);
		}
		else
		{
			if(top_node != nullptr)
				EvaluableNodeManager::UpdateIdempotencyFlagsForNonCyclicNodeTree(top_node);
		}
	}
}

void Parser::SkipWhitespaceAndAccumulateAttributes(EvaluableNode *target)
{
	while(pos < code.size())
	{
		//eat any whitespace
		if(size_t space_size = StringManipulation::IsUtf8Whitespace(code, pos); space_size > 0)
		{
			if(StringManipulation::IsUtf8Newline(code, pos) > 0)
			{
				lineNumber++;
				lineStartPos = pos + space_size;
			}

			pos += space_size;
			continue;
		}

		auto cur_char = code[pos];

		//if it's a comment or annotation, grab everything until the end of line
		if(cur_char == ';' || cur_char == '#')
		{
			bool annotation = (cur_char == '#');
			pos++; //skip semicolon

			//add on characters until end of line
			size_t start_pos = pos;
			while(pos < code.size())
			{
				cur_char = code[pos];
				if(cur_char != '\r' && cur_char != '\n')
					pos++;
				else
					break;
			}

			std::string cur_line;
			if(annotation)
			{
				//prepend the annotation with newlines if there is already a comment
				if(target->HasAnnotations())
					cur_line = "\r\n";
				cur_line.append(code.substr(start_pos, pos - start_pos));

				target->AppendAnnotations(cur_line);
			}
			else //comment
			{
				//prepend the comment with newlines if there is already a comment
				if(target->HasComments())
					cur_line = "\r\n";
				cur_line.append(code.substr(start_pos, pos - start_pos));

				target->AppendComments(cur_line);
			}
			continue;
		}

		//if it's a concurrent marker, set the property
		if(cur_char == '|' && pos + 1 < code.size() && code[pos + 1] == '|')
		{
			pos += 2;	//skip ||
			target->SetConcurrency(true);
			continue;
		}

		if(cur_char == '@')
		{
			pos++;	//skip @
			preevaluationNodes.push_back(target);
			continue;
		}

		//not caught, so exit
		break;
	}

	//if labeling source, prepend as comment
	//add 1 to line and column to make them 1-based instead of 0 based
	if(debugSources)
	{
		std::string new_comment = sourceCommentPrefix;
		new_comment += StringManipulation::NumberToString(GetCurrentLineNumber());
		new_comment += ' ';

		size_t column_number = GetCurrentCharacterNumberInLine();
		new_comment += StringManipulation::NumberToString(column_number);
		new_comment += ' ';
		new_comment += originalSource;
		new_comment += "\r\n";
		if(target->HasComments())
			new_comment += target->GetCommentsString();
		target->SetCommentsString(new_comment);
	}
}

std::string Parser::ParseString()
{
	pos++;

	std::string s;
	while(pos < code.size())
	{
		auto cur_char = code[pos];

		if(cur_char == '"')
			break;

		if(cur_char != '\\')
		{
			s.push_back(cur_char);
			pos++;
		}
		else //escaped character
		{
			pos++;
			if(pos < code.size())
			{
				cur_char = code[pos];
				switch(cur_char)
				{
				case '0':
					s.push_back('\0');
					break;
				case '"':
					s.push_back('"');
					break;
				case 't':
					s.push_back('\t');
					break;
				case 'n':
					s.push_back('\n');
					break;
				case 'r':
					s.push_back('\r');
					break;
				default:
					s.push_back(cur_char);
					break;
				}
			}
			pos++;
		}
	}

	pos++; //skip last double quote
	return s;
}

void Parser::SkipToEndOfIdentifier(bool allow_leading_label_marks)
{
	//eat any label marks
	if(allow_leading_label_marks)
	{
		while(pos < code.size() && code[pos] == '#')
			pos++;
	}

	//eat all characters until one that indicates end of identifier
	while(pos < code.size())
	{
		if(StringManipulation::IsUtf8Whitespace(code, pos))
			break;

		auto cur_char = code[pos];

		if(cur_char == '\\' && pos + 1 < code.size())
		{
			pos += 2;
			continue;
		}

		//check language characters
		if(cur_char == '#'
				|| cur_char == '(' || cur_char == ')'
				|| cur_char == '[' || cur_char == ']'
				|| cur_char == '{' || cur_char == '}'
				|| cur_char == ';')
			break;

		pos++;
	}
}

std::string Parser::GetNextIdentifier(bool allow_leading_label_marks)
{
	if(pos >= code.size()) [[unlikely]]
		return std::string();

	//if quoted string, then go until the next end quote
	if(code[pos] == '"')
	{
		return ParseString();
	}
	else
	{
		size_t start_pos = pos;
		SkipToEndOfIdentifier(allow_leading_label_marks);
		return std::string(code.substr(start_pos, pos - start_pos));
	}
}

EvaluableNode *Parser::GetNextToken(EvaluableNode *parent_node, bool parsing_assoc_key)
{
	EvaluableNode *new_token = evaluableNodeManager->AllocNode(ENT_NULL);

	SkipWhitespaceAndAccumulateAttributes(new_token);
	if(pos >= code.size()) [[unlikely]]
	{
		FreeNode(new_token);
		return nullptr;
	}

	auto cur_char = code[pos];

	if(cur_char == '(' || cur_char == '[' || cur_char == '{') //identifier as command
	{
		pos++;
		numOpenParenthesis++;

		//only accumulate attributes for opcodes -- attributes for [ and { must be before the character
		if(cur_char == '(')
			SkipWhitespaceAndAccumulateAttributes(new_token);

		if(pos >= code.size()) [[unlikely]]
		{
			FreeNode(new_token);
			return nullptr;
		}

		if(cur_char == '(')
		{
			std::string token = GetNextIdentifier();
			EvaluableNodeType token_type = GetEvaluableNodeTypeFromString(token);

			if(IsEvaluableNodeTypeValid(token_type) && !IsEvaluableNodeTypeTerminalNode(token_type))
			{
				new_token->SetType(token_type, false);
			}
			else
			{
				EmitWarning("Invalid opcode \"" + token + "\"; transforming to apply opcode using the invalid opcode type");

				new_token->SetType(ENT_APPLY, false);
				new_token->AppendOrderedChildNode(evaluableNodeManager->AllocNode(token));
			}
		}
		else if(cur_char == '[')
		{
			new_token->SetType(ENT_LIST, false);
		}
		else if(cur_char == '{')
		{
			new_token->SetType(ENT_ASSOC, false);
		}

		return new_token;
	}
	else if(cur_char == ')' || cur_char == ']' || cur_char == '}')
	{
		EvaluableNodeType parent_node_type = ENT_NULL;
		if(parent_node != nullptr)
			parent_node_type = parent_node->GetType();

		//make sure the closing character and type match
		if(cur_char == ']')
		{
			if(parent_node_type != ENT_LIST)
				EmitWarning("Mismatched ]");
		}
		else if(cur_char == '}')
		{
			if(parent_node_type != ENT_ASSOC && !parsing_assoc_key)
				EmitWarning("Mismatched }");
		}

		pos++; //skip closing parenthesis
		numOpenParenthesis--;
		FreeNode(new_token);
		return nullptr;
	}
	else if(StringManipulation::IsUtf8ArabicNumerals(cur_char) || cur_char == '-' || cur_char == '.')
	{
		size_t start_pos = pos;
		SkipToEndOfIdentifier();
		std::string s(code.substr(start_pos, pos - start_pos));

		//check for special values
		double value = 0.0;
		if(s == ".null")
		{
			//token is already null
			return new_token;
		}
		if(s == ".true")
		{
			new_token->SetTypeViaBoolValue(true, false);
			return new_token;
		}
		else if(s == ".false")
		{
			new_token->SetTypeViaBoolValue(false, false);
			return new_token;
		}
		if(s == ".infinity")
		{
			value = std::numeric_limits<double>::infinity();
		}
		else if(s == "-.infinity")
		{
			value = -std::numeric_limits<double>::infinity();
		}
		else
		{
			auto [converted_value, success] = Platform_StringToNumber(s);
			if(success)
				value = converted_value;
		}

		new_token->SetTypeViaNumberValue(value, false);
		return new_token;
	}
	else if(cur_char == '"')
	{
		new_token->SetType(ENT_STRING, false);
		new_token->SetStringValue(ParseString());
		return new_token;
	}
	else //identifier
	{
		//store the identifier
		new_token->SetType(ENT_SYMBOL, false);
		new_token->SetStringValue(GetNextIdentifier());
		return new_token;
	}
}

void Parser::FreeNode(EvaluableNode *node)
{
	evaluableNodeManager->FreeNode(node);
	if(preevaluationNodes.size() > 0 && preevaluationNodes.back() == node)
		preevaluationNodes.pop_back();
}

//given a node, traverses the node via index and returns that child, nullptr if invalid
static EvaluableNode *GetNodeRelativeToIndex(EvaluableNode *node, EvaluableNode *index_node)
{
	if(node == nullptr)
		return nullptr;

	//if it's an assoc, then treat the index as a string
	if(node->IsAssociativeArray())
	{
		auto [valid, index_sid] = EvaluableNode::ToStringIDIfExists(index_node, true);
		if(!valid)
			return nullptr;

		auto node_mcn = node->GetMappedChildNodesViewOnAssoc();
		auto found = node_mcn.find(index_sid);
		if(found != end(node_mcn))
			return found->second;
		return nullptr;
	}

	//null is only a valid lookup for associative arrays
	if(EvaluableNode::IsNull(index_node))
		return nullptr;

	//otherwise treat the index as a number for a list
	size_t index = static_cast<size_t>(EvaluableNode::ToNumber(index_node));
	auto &node_ocn = node->GetOrderedChildNodes();
	if(index < node_ocn.size())
		return node_ocn[index];

	//didn't find anything
	return nullptr;
}

//given a node, traverses the node via the walk path and returns that child, nullptr if invalid
static EvaluableNode *GetNodeFromNodeAndWalkPath(EvaluableNode *node, EvaluableNode *walk_path)
{
	if(node == nullptr)
		return nullptr;

	if(walk_path != nullptr && walk_path->IsOrderedArray())
	{
		//traverse the nodes over each index to find the location
		auto &walk_path_ocn = walk_path->GetOrderedChildNodesReference();
		for(auto &index_node : walk_path_ocn)
		{
			node = GetNodeRelativeToIndex(node, index_node);
			if(node == nullptr)
				break;
		}

		return node;
	}
	else //immediate
	{
		return GetNodeRelativeToIndex(node, walk_path);
	}

	return nullptr;

}

EvaluableNode *Parser::GetNodeFromRelativeCodePath(EvaluableNode *path)
{
	if(path == nullptr) [[unlikely]]
		return nullptr;

	//traverse based on type
	switch(path->GetType())
	{

	case ENT_GET:
	{
		auto &path_ocn = path->GetOrderedChildNodesReference();
		if(path_ocn.size() < 2)
			return nullptr;

		EvaluableNode *result = GetNodeFromRelativeCodePath(path_ocn[0]);
		EvaluableNode *walk_path = path_ocn[1];
		return GetNodeFromNodeAndWalkPath(result, walk_path);
	}

	case ENT_TARGET:
	{
		//first parameter is the number of steps to crawl up in the parent tree
		auto &path_ocn = path->GetOrderedChildNodesReference();
		if(path_ocn.size() == 0)
			return path;

		EvaluableNode *step_node = path_ocn[0];
		if(EvaluableNode::IsNull(step_node))
			return path;

		//find the appropriate result
		EvaluableNode *result = path;

		auto step_node_type = step_node->GetType();
		if(step_node_type == ENT_NUMBER)
		{
			double step_value = EvaluableNode::ToNumber(step_node);

			//zero is not allowed here because that means it would attempt to replace itself with itself
			//within the data -- in actual runtime, 0 is allowed for target because other things can point to it,
			//but not during parsing
			if(step_value < 1)
				return nullptr;

			//crawl up parse tree
			size_t target_steps = static_cast<size_t>(step_value);
			for(size_t i = 0; i < target_steps; i++)
			{
				auto found = parentNodes->find(result);
				if(found == end(*parentNodes))
					return nullptr;

				result = found->second;
			}
		}
		else if(step_node_type == ENT_BOOL && step_node->GetBoolValueReference())
		{
			//climb up to the top
			while(true)
			{
				auto found = parentNodes->find(result);
				if(found == end(*parentNodes))
					break;

				result = found->second;
			}
		}
		else if(step_node_type != ENT_BOOL)
		{
			return nullptr;
		}

		if(path_ocn.size() > 1)
			return GetNodeFromNodeAndWalkPath(result, path_ocn[1]);

		return result;
	}

	default:
		return nullptr;
	}

	return nullptr;
}

void Unparser::Unparse(EvaluableNode *tree, EvaluableNode *parent, bool expanded_whitespace,
	size_t indentation_depth, bool need_initial_indent)
{
#ifdef AMALGAM_FAST_MEMORY_INTEGRITY
	AmlgAssert(!(cycleFree && tree != nullptr && tree->GetNeedCycleCheck()));
#endif

	if(result.size() > maxLength) [[unlikely]]
		return;

	//if need to check for circular references,
	// can skip if nullptr, as the code below this will handle nullptr and apply appropriate spacing
	if(!cycleFree && tree != nullptr)
	{
		//keep track of what was visited
		auto [dest_node_with_parent, inserted] = parentNodes.emplace(tree, parent);

		//if code already referenced, then print path to it
		if(!inserted)
		{
			preevaluationNeeded = true;

			EvaluableNodeManager enm;
			EvaluableNode *code_to_print = GetCodeForPathToSharedNodeFromParentAToParentB(enm,
				tree, parent, dest_node_with_parent->second);
			//unparse the path using a new set of parentNodes as to not pollute the one currently being unparsed
			EvaluableNode::ReferenceAssocType references;
			std::swap(parentNodes, references);
			Unparse(code_to_print, nullptr, expanded_whitespace, indentation_depth, need_initial_indent);
			std::swap(parentNodes, references);	//put the old parentNodes back
			//don't free code_to_print, but let enm's destructor clean it up

			return;
		}
	}

	//add indentation
	if(expanded_whitespace && need_initial_indent)
	{
		for(size_t i = 0; i < indentation_depth; i++)
			result.push_back(indentationCharacter);
	}

	if(tree == nullptr)
	{
		result.append(expanded_whitespace ? ".null\r\n" : ".null");
		return;
	}

	if(emitAttributes)
	{
		AppendAnnotations(tree, indentation_depth, expanded_whitespace);
		AppendComments(tree, indentation_depth, expanded_whitespace);

		if(tree->GetConcurrency() == true)
			result.append("||");

		//emit an @ to indicate that it needs to be translated into a map or is some other preevaluation
		if(preevaluationNeeded)
		{
			result.push_back('@');
			preevaluationNeeded = false;
		}
	}

	//check if it's an immediate/variable before deciding whether to surround with parenthesis
	EvaluableNodeType tree_type = tree->GetType();
	if(IsEvaluableNodeTypeTerminalNode(tree_type))
	{
		switch(tree_type)
		{
		case ENT_NULL:
			result.append(".null");
			break;
		case ENT_BOOL:
			result.append(tree->GetBoolValueReference() ? ".true" : ".false");
			break;
		case ENT_NUMBER:
			result.append(StringManipulation::NumberToString(tree->GetNumberValueReference()));
			break;
		case ENT_STRING:
		{
			auto sid = tree->GetStringIDReference();
			if(sid == string_intern_pool.NOT_A_STRING_ID)
			{
				result.append(".null");
			}
			else //legitimate string
			{
				result.push_back('"');

				auto s = tree->GetStringView();
				if(result.size() + s.size() > maxLength)
					return;

				if(NeedsBackslashify(s))
					result.append(Backslashify(s));
				else
					result.append(s);

				result.push_back('"');
			}
			break;
		}
		case ENT_SYMBOL:
		{
			auto s = tree->GetStringView();
			if(result.size() + s.size() > maxLength)
				return;
			result.append(s);
			break;
		}
		default:
			break;
		}
		if(expanded_whitespace)
			result.append("\r\n");
	}
	else
	{
		//emit opcode
		if(tree_type == ENT_LIST)
		{
			result.push_back('[');
		}
		else if(tree_type == ENT_ASSOC)
		{
			result.push_back('{');
		}
		else
		{
			result.push_back('(');
			result.append(GetStringFromEvaluableNodeType(tree_type));
		}

		//decide whether to expand whitespace of child nodes or write all on the same line
		bool recurse_expanded_whitespace = expanded_whitespace;
		if(expanded_whitespace)
		{
			//if small enough, just inline
			auto &ocn = tree->GetOrderedChildNodes();
			auto mcn = tree->GetMappedChildNodesView();

			//need to double count mapped child nodes because of keys
			size_t num_child_nodes = ocn.size() + 2 * mcn.size();
			if(num_child_nodes == 0)
			{
				recurse_expanded_whitespace = false;
			}
			else if(num_child_nodes <= 6 && num_child_nodes + indentation_depth <= 14)
			{
				//make sure all child nodes are leaf nodes and have no metadata
				bool all_leaf_nodes = true;
				for(auto cn : ocn)
				{
					if(cn != nullptr && (cn->GetNumChildNodes() > 0
						|| cn->HasComments() || cn->HasAnnotations()))
					{
						all_leaf_nodes = false;
						break;
					}
				}

				for(auto &cn : mcn | std::views::values)
				{
					//need to count the additional node for the string index
					if(cn != nullptr && (cn->GetNumChildNodes() > 0
						|| cn->HasComments() || cn->HasAnnotations()))
					{
						all_leaf_nodes = false;
						break;
					}
				}

				if(all_leaf_nodes)
					recurse_expanded_whitespace = false;
			}

			//if expanding out further, add extra whitespace
			if(recurse_expanded_whitespace)
				result.append("\r\n");
		}

		if(tree->IsAssociativeArray())
		{
			auto tree_mcn = tree->GetMappedChildNodesViewOnAssoc();
			bool initial_space = (tree_type != ENT_LIST && tree_type != ENT_ASSOC);
			if(!sortKeys)
			{
				for(auto &[k_id, k] : tree_mcn)
				{
					AppendAssocKeyValuePair(k_id, k, tree, recurse_expanded_whitespace, indentation_depth + 1, initial_space);
					initial_space = true;
				}
			}
			else //sortKeys
			{
				std::vector<StringInternPool::StringID> key_sids;
				key_sids.reserve(tree_mcn.size());
				for(auto &k_id : tree_mcn | std::views::keys)
					key_sids.push_back(k_id);

				std::sort(begin(key_sids), end(key_sids), StringIDNaturalCompareSort);

				for(auto &key_sid : key_sids)
				{
					auto k = tree_mcn.find(key_sid);
					AppendAssocKeyValuePair(k->first, k->second, tree, recurse_expanded_whitespace, indentation_depth + 1, initial_space);
					initial_space = true;
				}
			}
		}
		else if(tree->IsOrderedArray())
		{
			auto &tree_ocn = tree->GetOrderedChildNodesReference();
			if(sortKeys
				&& (GetChildNodeStructureType(tree_type) == OpcodeDetails::ChildNodeStructureType::UNORDERED
					|| GetChildNodeStructureType(tree_type)
					== OpcodeDetails::ChildNodeStructureType::ONE_POSITION_THEN_UNORDERED_OR_ONE_UNORDERED))
			{
				size_t starting_index = 0;
				if(GetChildNodeStructureType(tree_type) == OpcodeDetails::ChildNodeStructureType::ONE_POSITION_THEN_UNORDERED_OR_ONE_UNORDERED)
					starting_index = 1;

				std::vector<std::string> unordered_code;
				unordered_code.reserve(tree_ocn.size());

				//move current code out to reuse result buffer
				std::string previous_code;
				std::swap(previous_code, result);

				for(size_t i = 0; i < tree_ocn.size(); i++)
				{
					if(recurse_expanded_whitespace)
					{
						Unparse(tree_ocn[i], tree, true, indentation_depth + 1, true);
					}
					else //not expanded whitespace
					{
						//always insert a space since there's a keyword for the opcode
						result.push_back(' ');
						Unparse(tree_ocn[i], tree, false, indentation_depth + 1, true);
					}

					//move results into unordered_code
					unordered_code.emplace_back(std::move(result));
				}

				//move current code back in
				std::swap(previous_code, result);

				//clamp in case there are fewer child nodes than leading positional parameters
				std::stable_sort(begin(unordered_code) + std::min(starting_index, unordered_code.size()),
					end(unordered_code), StringManipulation::StringNaturalCompareSort);
				for(auto &uc : unordered_code)
					result.append(uc);
			}
			else //normal ordered child nodes
			{
				bool type_with_special_delimiter = (tree_type != ENT_LIST && tree_type != ENT_ASSOC);

				if(recurse_expanded_whitespace)
				{
					for(auto &e : tree_ocn)
						Unparse(e, tree, true, indentation_depth + 1, true);
				}
				else //not expanded whitespace
				{
					for(size_t i = 0; i < tree_ocn.size(); i++)
					{
						//if not the first or if it's not a type with a special delimiter, insert a space
						if(i > 0 || type_with_special_delimiter)
							result.push_back(' ');
						Unparse(tree_ocn[i], tree, false, indentation_depth + 1, true);
					}
				}
			}
		}

		if(transaction && tree == topNode)
		{
			//end of opening transactional; emit a space to ensure things don't get improperly joined
			result.push_back(' ');
		}
		else //close off node
		{
			//add closing parenthesis
			if(expanded_whitespace)
			{
				//indent if appropriate
				if(recurse_expanded_whitespace)
				{
					for(size_t i = 0; i < indentation_depth; i++)
						result.push_back(indentationCharacter);
				}

				if(tree_type == ENT_LIST)
					result.push_back(']');
				else if(tree_type == ENT_ASSOC)
					result.push_back('}');
				else
					result.push_back(')');

				result.push_back('\r');
				result.push_back('\n');
			}
			else
			{
				if(tree_type == ENT_LIST)
					result.push_back(']');
				else if(tree_type == ENT_ASSOC)
					result.push_back('}');
				else
					result.push_back(')');
			}
		}
	}
}

EvaluableNode *Unparser::GetCodeForPathToSharedNodeFromParentAToParentB(
	EvaluableNodeManager &enm, EvaluableNode *shared_node, EvaluableNode *a_parent, EvaluableNode *b_parent)
{
	if(shared_node == nullptr || a_parent == nullptr || b_parent == nullptr)
		return nullptr;

	//find all parent nodes of shared_node to find where b_parent links up, along with depth counts
	EvaluableNode::ReferenceCountType a_parent_nodes;
	size_t a_ancestor_depth = 1;
	while(a_parent != nullptr && a_parent_nodes.emplace(a_parent, a_ancestor_depth++).second == true)
		a_parent = parentNodes[a_parent];

	//restart at a depth of 1 in case something goes wrong
	a_ancestor_depth = 1;
	//keep track of nodes visited to make sure there's no cycle
	EvaluableNode::ReferenceSetType b_nodes_visited;
	//ids to traverse along the path
	EvaluableNode::OrderedType b_path_nodes;
	//the current node from path lowest_common_node
	EvaluableNode *lowest_common_node = shared_node;
	while(b_nodes_visited.insert(b_parent).second == true) //make sure not visited yet
	{
		//stop if found common parent node
		if(auto a_entry = a_parent_nodes.find(lowest_common_node); a_entry != end(a_parent_nodes))
		{
			a_ancestor_depth = a_entry->second;
			break;
		}

		//could not find a common ancestor, so error out
		if(lowest_common_node == nullptr) [[unlikely]]
		{
		#ifdef AMALGAM_FAST_MEMORY_INTEGRITY
			AmlgAssert(false);
		#endif
			return nullptr;
		}

		//each kind of child nodes
		if(b_parent->IsAssociativeArray())
		{
			StringInternPool::StringID key_id = StringInternPool::NOT_A_STRING_ID;
			auto bp_mcn = b_parent->GetMappedChildNodesViewOnAssoc();
			if(!sortKeys)
			{
				//look up which key corresponds to the value
				for(auto &[s_id, s] : bp_mcn)
				{
					if(s == lowest_common_node)
					{
						key_id = s_id;
						break;
					}
				}
			}
			else //sortKeys
			{
				std::vector<StringInternPool::StringID> key_sids;
				key_sids.reserve(bp_mcn.size());
				for(auto &k_id : bp_mcn | std::views::keys)
					key_sids.push_back(k_id);

				std::sort(begin(key_sids), end(key_sids), StringIDNaturalCompareSort);

				for(auto &key_sid : key_sids)
				{
					auto k = bp_mcn.find(key_sid);
					if(k->second == lowest_common_node)
					{
						key_id = k->first;
						break;
					}
				}
			}

			b_path_nodes.insert(begin(b_path_nodes), ParseFromKeyStringId(key_id, &enm));
		}
		else if(b_parent->IsOrderedArray())
		{
			auto &bp_ocn = b_parent->GetOrderedChildNodesReference();
			const auto &found = std::find(begin(bp_ocn), end(bp_ocn), lowest_common_node);
			auto index = std::distance(begin(bp_ocn), found);
			b_path_nodes.insert(begin(b_path_nodes), enm.AllocNode(static_cast<double>(index)));
		}
		else //didn't work... odd/error condition
		{
		#ifdef AMALGAM_FAST_MEMORY_INTEGRITY
			AmlgAssert(false);
		#endif
			return nullptr;
		}

		lowest_common_node = b_parent;
		b_parent = parentNodes[lowest_common_node];
	}

	//build code to get the reference
	EvaluableNode *target = enm.AllocNode(ENT_TARGET);

	//walk_path can either be an individual index or a list of indices to traverse
	EvaluableNode *walk_path = nullptr;
	if(b_path_nodes.size() == 1)
		walk_path = b_path_nodes[0];
	else
		walk_path = enm.AllocNode(b_path_nodes, false, true);

	//can't shortcut to use top node when accumulating a transaction or it may get assigned
	// to the incorrect node
	if(!transaction && lowest_common_node == topNode)
		target->AppendOrderedChildNode(enm.AllocNode(true));
	else
		target->AppendOrderedChildNode(enm.AllocNode(static_cast<double>(a_ancestor_depth)));

	if(b_path_nodes.size() > 0)
		target->AppendOrderedChildNode(walk_path);

	return target;
}

void Unparser::AppendComments(EvaluableNode *n, size_t indentation_depth, bool pretty)
{
	auto comment_lines = StringManipulation::SplitByLines(n->GetCommentsString());

#ifdef DEBUG_PARSER_PRINT_FLAGS
	//prints out extra comments for debugging
	if(n->GetIsIdempotent() || n->GetNeedCycleCheck())
	{
		if(indentation_depth > 0 && pretty)
			AppendNewlineWithIndentation(result, indentation_depth, pretty);

		//add comment sign
		result.push_back(';');
		if(n->GetIsIdempotent())
			result.append("idempotent ");
		if(n->GetNeedCycleCheck())
			result.append("need_cycle_check ");

		if(pretty)
			AppendNewlineWithIndentation(result, indentation_depth, pretty);
		else //need to end a comment with a newline even if not pretty
			result.append("\r\n");
	}
#endif

	if(comment_lines.size() == 0)
		return;

	//if not start of file, make sure there's an extra newline before the comments
	if(indentation_depth > 0 && pretty)
		AppendNewlineWithIndentation(result, indentation_depth, pretty);

	for(auto &comment : comment_lines)
	{
		//add comment sign
		result.push_back(';');
		result.append(comment);

		if(pretty)
			AppendNewlineWithIndentation(result, indentation_depth, pretty);
		else //need to end a comment with a newline even if not pretty
			result.append("\r\n");
	}
}

void Unparser::AppendAnnotations(EvaluableNode *n, size_t indentation_depth, bool pretty)
{
	auto annotations_lines = StringManipulation::SplitByLines(n->GetAnnotationsString());

	if(annotations_lines.size() == 0)
		return;

	//if not start of file, make sure there's an extra newline before the comments
	if(indentation_depth > 0 && pretty)
		AppendNewlineWithIndentation(result, indentation_depth, pretty);

	for(auto &annotation : annotations_lines)
	{
		//add annotation sign
		result.push_back('#');
		result.append(annotation);

		if(pretty)
			AppendNewlineWithIndentation(result, indentation_depth, pretty);
		else //need to end a comment with a newline even if not pretty
			result.append("\r\n");
	}
}

void Unparser::AppendAssocKeyValuePair(StringInternPool::StringID key_sid, EvaluableNode *n, EvaluableNode *parent,
	bool expanded_whitespace, size_t indentation_depth, bool need_initial_space)
{
	if(expanded_whitespace)
	{
		for(size_t i = 0; i < indentation_depth; i++)
			result.push_back(indentationCharacter);
	}
	else if(need_initial_space)
	{
		result.push_back(' ');
	}

	if(key_sid == string_intern_pool.NOT_A_STRING_ID)
	{
		result.append(".null");
	}
	else
	{
		auto key_str = string_intern_pool.GetStringViewFromID(key_sid);

		if(!DoesStringNeedUnparsingToKey(key_str))
		{
			//surround in quotes only if needed
			if(HasCharactersBeyondIdentifier(key_str))
			{
				result.push_back('"');
				result.append(Backslashify(key_str));
				result.push_back('"');
			}
			else
			{
				result.append(key_str);
			}
		}
		else //raw code
		{
			//skip the 0 character at the beginning
			std::string_view code_string(key_str.data() + 1, key_str.size() - 1);
			result.append(code_string);
		}
	}

	//space between key and value
	result.push_back(' ');

	Unparse(n, parent, expanded_whitespace, indentation_depth + 1, false);
}

std::tuple<EvaluableNodeReference, std::vector<std::string>, size_t, bool>
Parse(std::string_view code_string, EvaluableNodeManager *enm, bool transactional_parse, std::string *original_source,
	bool debug_sources, bool allow_file_loading, Parser *parent_parser)
{
	Parser::Buffers buffers;
	Parser parser(code_string, enm, transactional_parse, original_source, debug_sources, allow_file_loading,
		parent_parser, &buffers);
	EvaluableNode *top_node = parser.ParseCode();
	parser.PreevaluateNodes(top_node);
	return parser.ExtractResults(top_node);
}

std::string Unparse(EvaluableNode *tree,
	bool expanded_whitespace, bool emit_attributes, bool sort_keys,
	bool first_of_transactional_unparse, size_t starting_indentation, size_t max_length)
{
	Unparser unparser(tree, emit_attributes, sort_keys, first_of_transactional_unparse, max_length);
	unparser.Unparse(tree, nullptr, expanded_whitespace, starting_indentation, starting_indentation > 0);
	return unparser.ExtractResult();
}

EvaluableNodeReference ParseFromKeyString(std::string &code_string, EvaluableNodeManager *enm)
{
	if(code_string.size() == 0 || code_string[0] != '\0')
		return EvaluableNodeReference(enm->AllocNode(ENT_STRING, code_string), true);

	std::string_view escaped_string(&code_string[1], code_string.size() - 1);
	auto [node, warnings, char_with_error, code_complete] = Parse(escaped_string, enm);
	return node;
}

EvaluableNodeReference ParseFromKeyStringId(StringInternPool::StringID code_string_id,
	EvaluableNodeManager *enm)
{
	if(code_string_id == string_intern_pool.NOT_A_STRING_ID) [[unlikely]]
		return EvaluableNodeReference::Null();

	std::string_view code_string = string_intern_pool.GetStringViewFromID(code_string_id);
	if(code_string.size() == 0 || code_string[0] != '\0')
		return EvaluableNodeReference(enm->AllocNode(ENT_STRING, code_string_id), true);

	std::string_view escaped_string(&code_string[1], code_string.size() - 1);
	auto [node, warnings, char_with_error, code_complete] = Parse(escaped_string, enm);
	return node;
}

StringInternPool::StringID ParseFromKeyStringIdToStringIdWithReference(StringInternPool::StringID code_string_id)
{
	if(code_string_id == string_intern_pool.NOT_A_STRING_ID) [[unlikely]]
		return string_intern_pool.NOT_A_STRING_ID;

	std::string_view code_string = string_intern_pool.GetStringViewFromID(code_string_id);
	if(code_string.size() == 0 || code_string[0] != '\0')
		return string_intern_pool.CreateStringReference(code_string_id);

	std::string escaped_string(&code_string[1], code_string.size() - 1);
	return string_intern_pool.CreateStringReference(escaped_string);
}

double ParseNumberFromKeyStringId(StringInternPool::StringID code_string_id)
{
	if(code_string_id == string_intern_pool.NOT_A_STRING_ID) [[unlikely]]
		return std::numeric_limits<double>::quiet_NaN();

	std::string_view code_string = string_intern_pool.GetStringViewFromID(code_string_id);
	if(code_string.size() == 0 || code_string[0] != '\0')
		return std::numeric_limits<double>::quiet_NaN();

	std::string_view escaped_string(&code_string[1], code_string.size() - 1);

	auto [number_value, success] = Platform_StringToNumber(escaped_string);
	if(!success)
		return std::numeric_limits<double>::quiet_NaN();

	return number_value;
}

std::string UnparseToKeyString(EvaluableNode *tree)
{
	//handle quick types
	if(tree != nullptr)
	{
		auto type = tree->GetType();
		if(type == ENT_STRING || type == ENT_SYMBOL)
		{
			auto string_value = tree->GetStringView();
			if(string_value.size() > 0 && string_value[0] != '\0')
				return std::string(string_value);
		}
		else if(type == ENT_NUMBER)
		{
			return UnparseNumberToKeyString(tree->GetNumberValueReference());
		}
		else if(type == ENT_BOOL)
		{
			return string_intern_pool.GetStringFromID(GetStringIdFromBuiltInStringId(tree->GetBoolValueReference() ? ENBISI_true_key : ENBISI_false_key));
		}
	}

	std::string unparsed = Unparse(tree, false, false, true);

	//need to insert a \0 this way, otherwise certain string methods will skip the null terminator
	std::string str;
	str.assign(1, '\0');
	str.insert(1, unparsed.data(), unparsed.size());
	return str;
}

} //namespace EvaluableNodeParsing
