#include "core/error/error.h"
#include "core/math/math.inl"
#include "core/strings/string.inl"
#include "resource/expression_language.inl"
#include <limits.h> // UINT_MAX
#include <math.h>
#include <stdlib.h> // strtof
#include <string.h> // strncmp
#if CROWN_PLATFORM_WINDOWS
#   include <malloc.h> // alloca
#else
#   include <alloca.h>
#endif

namespace crown
{
namespace expression_language
{
	/// Byte code constants.
	///
	/// If the upper 12 bits of the byte code do not match one of these values, the operation is
	/// BC_PUSH_FLOAT and the byte code specify the 32 bit float to push. If the upper 12 bits
	/// match one of these values (which are all NaNs, so they should never appear as regular
	/// floats), the operation will instead be the one matching.
	///
	/// The remaining 20 bits of the byte code are used for the id of functions and variables.
	enum ByteCode { BC_FUNCTION = 0x7f800000, BC_PUSH_VAR = 0x7f900000, BC_END = 0x7fa00000 };

	/// Returns the byte code operation part of the byte code word.
	static inline unsigned bc_mask(unsigned i)
	{
		return i & 0xfff00000;
	}

	/// Returns the id part of the byte code word.
	static inline unsigned id_mask(unsigned i)
	{
		return i & 0x000fffff;
	}

	/// Opcodes for functions
	enum OpCode
	{
		OP_ADD,
		OP_SUB,
		OP_MUL,
		OP_DIV,
		OP_UNARY_MINUS,
		OP_NOP,
		OP_SIN,
		OP_COS,
		OP_ABS,
		OP_MATCH,
		OP_MATCH_2D
	};

	inline float fmax(float a, float b)
	{
		return a > b ? a : b;
	}

	inline float length(float a, float b)
	{
		return fsqrt((b - a) * (b - a));
	}

	inline float match(float a, float b)
	{
		return fmax(1.0f - length(a, b), 0.0f);
	}

	inline float match2d(float a, float b, float c, float d)
	{
		return match(a, b) * match(c, d);
	}

	/// Computes the function specified by @a op_code on the @a stack.
	static inline void default_compute_function(int op_code, Stack &stack)
	{
#define POP() pop(stack)
#define PUSH(f) push(stack, f)

		float a, b, c, d;

		switch (op_code) {
		case OP_ADD: b = POP(); a = POP(); PUSH(a + b); break;
		case OP_SUB: b = POP(); a = POP(); PUSH(a - b); break;
		case OP_MUL: b = POP(); a = POP(); PUSH(a * b); break;
		case OP_DIV: b = POP(); a = POP(); PUSH(a / b); break;
		case OP_UNARY_MINUS: PUSH(-POP()); break;
		case OP_SIN: PUSH(fsin(POP())); break;
		case OP_COS: PUSH(fcos(POP())); break;
		case OP_ABS: a = POP(); PUSH(fabs(a)); break;
		case OP_MATCH: b = POP(); a = POP(); PUSH(match(a, b)); break;
		case OP_MATCH_2D: d = POP(); c = POP(); b = POP(); a = POP(); PUSH(match2d(a, b, c, d)); break;
		case OP_NOP: break;
		default:
			CE_FATAL("Unknown opcode");
		}

#undef POP
#undef PUSH
	}

	/// Union to cast through to convert between float and unsigned.
	union FloatAndUnsigned
	{
		float f;
		unsigned u;
	};

	static inline float unsigned_to_float(unsigned u)
	{
		FloatAndUnsigned fu;
		fu.u = u;
		return fu.f;
	}

	bool is_constant(const u32 *byte_code)
	{
		return byte_code[0] != BC_END
			&& bc_mask(byte_code[0]) != BC_PUSH_VAR
			&& byte_code[1] == BC_END;
	}

	bool run(Stack &stack
		, const u32 *byte_code
		, const f32 *variables
		, ComputeFunction compute_function
		)
	{
		if (compute_function == NULL)
			compute_function = default_compute_function;

		const unsigned *p = byte_code;
		while (true) {
			unsigned bc = *p++;
			unsigned op = bc_mask(bc);
			unsigned id = id_mask(bc);
			switch (op) {
			case BC_PUSH_VAR:
				if (stack.size == stack.capacity) return false;
				stack.data[stack.size++] = variables[id];
				break;
			case BC_FUNCTION:
				compute_function((OpCode)id, stack);
				break;
			case BC_END:
				return true;
			default: // BC_PUSH_FLOAT
				if (stack.size == stack.capacity) return false;
				stack.data[stack.size++] = unsigned_to_float(bc);
				break;
			}
		}
	}

} // namespace expression_language

namespace expression_language
{
	static inline unsigned float_to_unsigned(float f)
	{
		FloatAndUnsigned fu;
		fu.f = f;
		return fu.u;
	}

#ifdef WIN32
	float strtof(const char *nptr, char **endptr)
	{
		return (float)strtod(nptr, endptr);
	}
#endif

	/// Represents a token in the expression language. The tokens are used
	/// both during the tokenization phase and as a representation of the
	/// program. (A list of tokens in reverse polish notation form.)
	struct Token
	{
		enum Enum
		{
			EMPTY,
			NUMBER,
			FUNCTION,
			VARIABLE,
			LEFT_PARENTHESIS,
			RIGHT_PARENTHESIS,
			UNKNOWN,
			COUNT
		};

		Enum type;
		union
		{
			u32 id;    // FUNCTION and VARIABLE tokens.
			f32 value; // NUMBER tokens.
		};

		explicit Token(Enum type = EMPTY, u32 id = 0)
			: type(type)
			, id(id)
		{
		}

		Token(Enum type, f32 value)
			: type(type)
			, value(value)
		{
		}
	};

	namespace compile_env
	{
		/// Finds a string in @a strings matching @a s of length @a len and returns its index.
		/// Returns UINT_MAX if no such string is found.
		static unsigned find_string(const char *s, unsigned len, unsigned num_strings, const char **strings)
		{
			for (unsigned i = 0; i < num_strings; ++i)
				if (strncmp(s, strings[i], len) == 0 && strlen32(strings[i]) == len)
					return i;
			return UINT_MAX;
		}

		/// Finds a token representing the identifier in the environment.
		static Token token_for_identifier(const CompileEnvironment &env
			, const char *identifier
			, u32 len
			)
		{
			unsigned i;
			if ((i = find_string(identifier, len, env.num_variables, env.variable_names)) != UINT_MAX) {
				return Token(Token::VARIABLE, i);
			} else if ((i = find_string(identifier, len, env.num_constants, env.constant_names)) != UINT_MAX) {
				return Token(Token::NUMBER, env.constant_values[i]);
			} else if ((i = find_string(identifier, len, env.num_functions, env.function_names)) != UINT_MAX) {
				return Token(Token::FUNCTION, i);
			} else {
				return Token(Token::UNKNOWN);
			}
		}

	} // namespace compile_env

	/// Tokenizes the source code @a p into a sequence of tokens. The environment @a env
	/// is used for looking up source code identifiers.
	/// Returns the total number of tokens. If the returned number is greater than the @a capacity, only
	/// the first @a capacity items will be converted.
	static u32 tokenize(Token *tokens
		, u32 capacity
		, const char *p
		, const CompileEnvironment &env
		, CompileMode::Enum mode
		)
	{
		using namespace compile_env;

		// Determines if the next + or - is a binary or unary operator.
		bool binary = false;

		u32 num_tokens = 0;

		while (*p != 0) {
			Token token;

			// Numbers
			if ((*p >= '0' && *p <= '9')
				|| (*p == '.' && mode == CompileMode::SINGLE_VALUE && p[1] >= '0' && p[1] <= '9')) {
				char *out;
				token = Token(Token::NUMBER, strtof(p, &out));
				p = out;
				binary = true;
				// Identifiers
			} else if ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p == '_')) {
				const char *identifier = p;
				while ((*p >= 'a' && *p <= 'z') || (*p >= 'A' && *p <= 'Z') || (*p == '_') || (*p >= '0' && *p <= '9'))
					p++;
				token = token_for_identifier(env, identifier, u32(p - identifier));
				binary = true;
				// Operators
			} else {
				switch (*p) {
				case '(': token = Token(Token::LEFT_PARENTHESIS); binary = false; break;
				case ')': token = Token(Token::RIGHT_PARENTHESIS); binary = true; break;
				case ' ': case '\t': case '\n': case '\r': break;
				case '-':
				case '+': {
					const char *unary = *p == '-' ? "u-" : "u+";
					token = token_for_identifier(env, binary ? p : unary, binary ? 1 : 2);
					binary = false;
					break;
				}
				default: {
					const bool pair = p[1]
						&& find_string(p, 2, env.num_functions, env.function_names) != UINT_MAX;
					token = token_for_identifier(env, p, pair ? 2 : 1);
					if (pair)
						++p;

					binary = false;
					break;
				}
				}
				++p;
			}

			if (token.type == Token::EMPTY)
				continue;

			if (token.type == Token::UNKNOWN) {
				if (mode == CompileMode::SINGLE_VALUE)
					return 0;

				token = Token(Token::NUMBER, 0.0f);
			}

			if (num_tokens < capacity)
				tokens[num_tokens] = token;
			++num_tokens;
		}

		return num_tokens;
	}

	const int NUM_DEFAULT_FUNCTIONS = 12;

	/// Sets up the functions that should be usable in the language.
	static unsigned setup_functions(const char **names, Function *functions, unsigned capacity)
	{
		CE_ASSERT(capacity >= NUM_DEFAULT_FUNCTIONS, "Not enough space for default functions");
		CE_UNUSED(capacity);
		names[0] = ","; functions[0] = Function(OP_NOP, 1, 0);
		names[1] = "+"; functions[1] = Function(OP_ADD, 12, 2);
		names[2] = "-"; functions[2] = Function(OP_SUB, 12, 2);
		names[3] = "*"; functions[3] = Function(OP_MUL, 13, 2);
		names[4] = "/"; functions[4] = Function(OP_DIV, 13, 2);
		names[5] = "u-"; functions[5] = Function(OP_UNARY_MINUS, 16, 1);
		names[6] = "u+"; functions[6] = Function(OP_NOP, 16, 0);
		names[7] = "sin"; functions[7] = Function(OP_SIN, 17, 1);
		names[8] = "cos"; functions[8] = Function(OP_COS, 17, 1);
		names[9] = "abs"; functions[9] = Function(OP_ABS, 17, 1);
		names[10] = "match"; functions[10] = Function(OP_MATCH, 17, 2);
		names[11] = "match_2d"; functions[11] = Function(OP_MATCH_2D, 17, 4);
		return NUM_DEFAULT_FUNCTIONS;
	}

	u32 compile(u32 *byte_code
		, u32 capacity
		, const char *source
		, const CompileEnvironment &env
		, CompileMode::Enum mode
		)
	{
		const bool single = mode == CompileMode::SINGLE_VALUE;
		const u32 num_tokens = tokenize(NULL, 0, source, env, mode);
		// Bound the temporary stack space used for user-entered expressions.
		if (single && (num_tokens == 0 || num_tokens > 4096))
			return 0;

		Token *tokens = (Token *)alloca(sizeof(Token) * num_tokens);
		tokenize(tokens, num_tokens, source, env, mode);

		// Each token emits at most one instruction, so convert in place.
		Token *rpl = tokens;
		u32 num_rpl = 0;

		// Deeper parentheses take precedence over every operator in the outer expression.
		struct Pending
		{
			u32 id;
			s32 level;
		};
		Pending *pending = (Pending *)alloca(sizeof(Pending) * num_tokens);
		u32 num_pending = 0;

		// Track the expected number of arguments at each parenthesis level.
		u32 *remaining = single ? (u32 *)alloca(sizeof(u32) * num_tokens) : NULL;
		u32 arity = 1;
		bool have_operand = false;
		s32 par_level = 0;
		for (u32 i = 0; i < num_tokens; ++i) {
			const Token &token = tokens[i];
			switch (token.type) {
			case Token::NUMBER:
			case Token::VARIABLE:
				if (single && have_operand)
					return 0;

				have_operand = true;
				rpl[num_rpl++] = token;
				break;
			case Token::LEFT_PARENTHESIS:
				if (single) {
					if (have_operand)
						return 0;

					remaining[par_level] = arity;
					arity = 1;
				}
				++par_level;
				break;
			case Token::RIGHT_PARENTHESIS:
				if (single && (!have_operand || par_level == 0 || remaining[par_level - 1] != 1))
					return 0;

				--par_level;
				break;
			case Token::FUNCTION: {
				const Function &fn = env.function_values[token.id];
				if (single) {
					const bool comma = env.function_names[token.id][0] == ',';
					const bool binary = comma || fn.op_code <= OP_DIV;
					if (binary != have_operand)
						return 0;

					if (comma) {
						if (par_level == 0 || remaining[par_level - 1] == 1)
							return 0;

						--remaining[par_level - 1];
					} else if (fn.op_code > OP_NOP) {
						if (i + 1 == num_tokens || tokens[i + 1].type != Token::LEFT_PARENTHESIS)
							return 0;

						arity = fn.arity;
					}
				}

				have_operand = false;
				while (num_pending) {
					const Pending &top = pending[num_pending - 1];
					if (top.level < par_level
						|| (top.level == par_level
						&& env.function_values[top.id].precedence < fn.precedence))
						break;

					rpl[num_rpl++] = Token(Token::FUNCTION, top.id);
					--num_pending;
				}
				pending[num_pending++] = { token.id, par_level };
				break;
			}
			default:
				CE_FATAL("Unknown token");
				break;
			}
		}

		if (single && (!have_operand || par_level != 0))
			return 0;

		while (num_pending)
			rpl[num_rpl++] = Token(Token::FUNCTION, pending[--num_pending].id);

		// Fold constants in place. Track stack depth separately from instruction count.
		u32 depth = 0;
		u32 size = 0;
		for (u32 i = 0; i < num_rpl; ++i) {
			const Token &t = rpl[i];
			if (t.type == Token::FUNCTION) {
				const Function &fn = env.function_values[t.id];
				if (single && depth < fn.arity)
					return 0;

				f32 data[4];
				CE_ASSERT(fn.arity <= countof(data), "Too many arguments to function");
				CE_ASSERT(size >= fn.arity, "Too few arguments to function");
				depth -= fn.arity;
				Stack stack(data, countof(data));
				for (u32 j = size - fn.arity; j < size && rpl[j].type == Token::NUMBER; ++j)
					push(stack, rpl[j].value);
				if (stack.size == fn.arity) {
					env.compute_function(fn.op_code, stack);
					size -= fn.arity;
					for (u32 j = 0; j < stack.size; ++j)
						rpl[size++] = Token(Token::NUMBER, stack.data[j]);
					depth += stack.size;
					continue;
				}
			}

			rpl[size++] = t;
			++depth;
		}

		if (single) {
			if (depth != 1)
				return 0;
			for (u32 i = 0; i < size; ++i)
				if (rpl[i].type == Token::NUMBER && !isfinite(rpl[i].value))
					return 0;
		}

		for (u32 i = 0; i < size && i < capacity; ++i) {
			const Token &t = rpl[i];
			switch (t.type) {
			case Token::NUMBER:
				byte_code[i] = float_to_unsigned(t.value);
				break;
			case Token::VARIABLE:
				byte_code[i] = BC_PUSH_VAR + t.id;
				break;
			case Token::FUNCTION:
				byte_code[i] = BC_FUNCTION + env.function_values[t.id].op_code;
				break;
			default:
				CE_FATAL("Unknown token");
				break;
			}
		}

		if (size < capacity)
			byte_code[size] = BC_END;
		return size + 1;
	}

	u32 compile(u32 *byte_code
		, u32 capacity
		, const char *source
		, u32 num_variables
		, const char **variables
		, u32 num_constants
		, const char **constant_names
		, const f32 *constant_values
		, CompileMode::Enum mode
		)
	{
		const char *function_names[NUM_DEFAULT_FUNCTIONS];
		Function functions[NUM_DEFAULT_FUNCTIONS];
		u32 num_functions = setup_functions(function_names, functions, NUM_DEFAULT_FUNCTIONS);

		CompileEnvironment env;
		env.num_variables = num_variables;
		env.variable_names = variables;
		env.num_constants = num_constants;
		env.constant_names = constant_names;
		env.constant_values = constant_values;
		env.num_functions = num_functions;
		env.function_names = function_names;
		env.function_values = functions;
		env.compute_function = default_compute_function;

		return compile(byte_code, capacity, source, env, mode);
	}

} // namespace expression_language

} // namespace crown
