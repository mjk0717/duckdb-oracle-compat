#include "core_functions/scalar/string_functions.hpp"

#include "duckdb/common/exception.hpp"
#ifdef DUCKDB_ORACLE_COMPAT
#include "duckdb/planner/expression/bound_constant_expression.hpp"
#endif
#include "duckdb/common/vector_operations/vector_operations.hpp"
#include "duckdb/common/vector_operations/ternary_executor.hpp"
#include "duckdb/function/scalar/string_common.hpp"
#include "duckdb/function/scalar/text_result.hpp"

#include <string.h>
#include <ctype.h>
#include <unordered_map>

namespace duckdb {

static idx_t NextNeedle(const char *input_haystack, idx_t size_haystack, const char *input_needle,
                        const idx_t size_needle) {
	// Needle needs something to proceed
	if (size_needle > 0 && size_haystack > 0) {
		auto position = FindStrInStr(const_uchar_ptr_cast(input_haystack), size_haystack,
		                             const_uchar_ptr_cast(input_needle), size_needle);
		if (position != DConstants::INVALID_INDEX) {
			return position;
		}
	}
	// Did not find the needle
	return size_haystack;
}

static string_t ReplaceScalarFunction(const string_t &haystack, const string_t &needle, const string_t &thread,
                                      vector<char> &result) {
	// Get information about the needle, the haystack and the "thread"
	auto input_haystack = haystack.GetData();
	auto size_haystack = haystack.GetSize();

	auto input_needle = needle.GetData();
	auto size_needle = needle.GetSize();

	auto input_thread = thread.GetData();
	auto size_thread = thread.GetSize();

	//  Reuse the buffer
	result.clear();

	for (;;) {
		//  Append the non-matching characters
		auto string_position = NextNeedle(input_haystack, size_haystack, input_needle, size_needle);
		result.insert(result.end(), input_haystack, input_haystack + string_position);
		input_haystack += string_position;
		size_haystack -= string_position;

		//  Stop when we have read the entire haystack
		if (size_haystack == 0) {
			break;
		}

		//  Replace the matching characters
		result.insert(result.end(), input_thread, input_thread + size_thread);
		input_haystack += size_needle;
		size_haystack -= size_needle;
	}

	return string_t(result.data(), UnsafeNumericCast<uint32_t>(result.size()));
}

#ifdef DUCKDB_ORACLE_COMPAT
static unique_ptr<FunctionData> BindOracleReplace(BindScalarFunctionInput &input) {
	// A literal NULL deletes each match. Bind the empty replacement once to use the ordinary executor.
	auto replacement = input.TryGetConstant(2);
	if (replacement && replacement->IsNull()) {
		input.GetArguments()[2] = make_uniq<BoundConstantExpression>(Value(""));
	}
	return nullptr;
}
#endif

static void ReplaceFunction(DataChunk &args, ExpressionState &state, Vector &result) {
	const auto &haystack_vector = args.data[0];
	const auto &needle_vector = args.data[1];
	const auto &thread_vector = args.data[2];

	vector<char> buffer;
#ifdef DUCKDB_ORACLE_COMPAT
	// In REPLACE a NULL replacement removes matches, while a NULL search string leaves the source intact.
	if (needle_vector.Validity().CanHaveNull() || thread_vector.Validity().CanHaveNull()) {
		const auto strings = haystack_vector.Values<string_t>();
		const auto needles = needle_vector.Values<string_t>();
		const auto replacements = thread_vector.Values<string_t>();
		auto writer = FlatVector::Writer<string_t>(result, args.size());
		for (idx_t i = 0; i < args.size(); i++) {
			if (!strings[i].IsValid()) {
				writer.WriteNull();
				continue;
			}
			const auto source = strings[i].GetValue();
			const auto replacement = replacements[i].IsValid() ? replacements[i].GetValue() : string_t("");
			const auto output = needles[i].IsValid()
			                        ? ReplaceScalarFunction(source, needles[i].GetValue(), replacement, buffer)
			                        : source;
			if (!output.GetSize()) {
				writer.WriteNull();
			} else {
				writer.WriteValue(output);
			}
		}
		return;
	}
#endif
	auto &heap = StringVector::GetStringHeap(result);
	TernaryExecutor::Execute<string_t, string_t, string_t, string_t>(
	    haystack_vector, needle_vector, thread_vector, result,
	    [&](string_t input_string, string_t needle_string, string_t thread_string) {
		    return TextResult(
		        heap.AddString(ReplaceScalarFunction(input_string, needle_string, thread_string, buffer)));
	    });
}

ScalarFunction ReplaceFun::GetFunction() {
	ScalarFunction fun({}, LogicalType::VARCHAR, ReplaceFunction);
#ifdef DUCKDB_ORACLE_COMPAT
	fun.SetBindCallback(BindOracleReplace);
	fun.SetNullHandling(FunctionNullHandling::SPECIAL_HANDLING);
#endif
	fun.GetSignature()
	    .AddParameter("string", LogicalType::VARCHAR)
	    .AddParameter("source", LogicalType::VARCHAR)
	    .AddParameter("target", LogicalType::VARCHAR);
	return fun;
}

} // namespace duckdb
