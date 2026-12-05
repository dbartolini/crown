/// This file implements a small language for computing arithmetic expressions,
/// such as (a + b)*3 - sin(y). It allows you freedom in specifying variable
/// dependencies, while avoiding the complexities of a full blown scripting
/// language.
///
/// The language allows for constants (which are converted to numbers at compile
/// time) and variables (which are evaluated as numbers during run time).
/// The language has a fixed small set of operators and functions (more are easy
/// to add). All constants, variables and stack values used by the language are
/// 32 bit floats.
///
/// During the compilation phase, the source string is compiled to byte code
/// which is run during the run phase. The virtual machine is a simple stack-based
/// machine with the stack explicitly supplied by the caller.
///
/// All instructions in the byte code are 32-bit wide. The instruction is either
/// a regular float in which case the operation is BC_PUSH_FLOAT -- the float is
/// pushed to the stack, or it is a NaN. If the float is a NaN, the mantissa is
/// used to encode the type of operation and additional data. The first three bits
/// encode the operation and the remaining 20 bits encode the operation data.
///
/// NAN_MARKER (9) BC_PUSH_VAR (3)	id (20)		Pushes the variable with the specified id.
///	NAN_MARKER (9) BC_FUNCTION (3)	id (20)		Computes the function with the specified id.
/// NAN_MARKER (9) BC_END (3)	    zero (20)	Marks the end of the byte code.
/// float (32)									Pushes the float.

#pragma once

#include "config.h"

namespace crown
{
namespace expression_language
{
	/// Represents the working stack.
	struct Stack
	{
		float *data;
		unsigned size;
		unsigned capacity;

		Stack(float *data, unsigned capacity)
			: data(data)
			, size(0)
			, capacity(capacity)
		{
		}
	};

	///
	f32 pop(Stack &stack);

	///
	void push(Stack &stack, f32 f);

	typedef void (*ComputeFunction)(int op_code, Stack &stack);

	/// Describes a function.
	struct Function
	{
		Function()
		{
		}

		Function(int op_code, unsigned precedence, unsigned arity)
			: op_code(op_code)
			, precedence(precedence)
			, arity(arity)
		{
		}

		int op_code;         ///< The opcode of the function.
		unsigned precedence; ///< The precedence of the function operator.
		unsigned arity;      ///< The number of arguments that the function takes.
	};

	/// Represents the environment in which we are compiling -- the available variables,
	/// constants and functions.
	struct CompileEnvironment
	{
		unsigned num_variables;
		const char **variable_names;
		unsigned num_constants;
		const char **constant_names;
		const float *constant_values;
		unsigned num_functions;
		const char **function_names;
		const Function *function_values;
		ComputeFunction compute_function;
	};

	struct CompileMode
	{
		enum Enum
		{
			DEFAULT,
			SINGLE_VALUE,
			COUNT
		};
	};

	/// SINGLE_VALUE rejects unknown names and invalid arithmetic. Returns 0 on error.
	u32 compile(u32 *byte_code
		, u32 capacity
		, const char *source
		, const CompileEnvironment &env
		, CompileMode::Enum mode = CompileMode::DEFAULT
		);

	/// Compiles the @a source and stores the result in the @a byte_code.
	/// @a variables is a list of variable names. The position of the variable in
	/// the list should match the position when @a variables is sent to the run
	/// function.
	///
	/// @a constants and @a constant_values specifies a list of runtime constants
	/// and corresponding values. Constants are expanded to numbers at compile
	/// time.
	///
	/// Returns the number of compiled unsigned words. If the returned number is
	/// greater than @a byte_code_capacity, only the first @a byte_code_capacity
	/// words of the byte code are written to @a byte_code.
	u32 compile(u32 *byte_code
		, u32 byte_code_capacity
		, const char *source
		, u32 num_variables
		, const char **variables
		, u32 num_constants
		, const char **constants
		, const f32 *constant_values
		, CompileMode::Enum mode = CompileMode::DEFAULT
		);

	/// Whether the compiled expression consists of a single literal.
	bool is_constant(const u32 *byte_code);

	/// Runs the @a byte_code using the @a stack as execution stack.
	/// @a variables is a list of variable values to use for the execution.
	/// They should match the list of variable names supplied to the compile function.
	bool run(Stack &stack
		, const u32 *byte_code
		, const f32 *variables
		, ComputeFunction compute_function = NULL
		);

} // namespace expression_language

} // namespace crown
