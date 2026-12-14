#include "duckdb/main/extension/extension_loader.hpp"
#include "duckdb/function/window_function.hpp"
#include "duckdb/function/function_set.hpp"
#include "duckdb/common/exception/binder_exception.hpp"
#include "duckdb/common/vector_operations/binary_executor.hpp"
#include "duckdb/common/vector_operations/ternary_executor.hpp"
#include "duckdb/planner/expression.hpp"
#include "duckdb/planner/expression/bound_function_expression.hpp"
#include "duckdb/common/types/timestamp.hpp"
#include "core_functions/aggregate/algebraic/stddev.hpp"

namespace duckdb {
WindowFunction OracleNthLast();

namespace {

template <bool ROOT>
struct SampleOperation : public STDDevBaseOperation {
	template <class T, class STATE>
	static void Finalize(STATE &state, T &target, AggregateFinalizeData &data) {
		if (!state.count) {
			data.ReturnNull();
		} else if (state.count == 1) {
			target = 0;
		} else {
			auto sample = state.dsquared / (state.count - 1);
			target = ROOT ? std::sqrt(sample) : sample;
		}
	}
};

template <bool ROOT>
void RegisterSample(ExtensionLoader &loader, const char *name) {
	auto fn = AggregateFunction::UnaryAggregate<StddevState, double, double, SampleOperation<ROOT>>(
	    LogicalType::DOUBLE, LogicalType::DOUBLE);
	fn.SetName(Identifier(name));
	loader.RegisterFunction(std::move(fn));
}

// An aggregate holds only the best key and the aggregate of ties. Never retain the
// input rows or materialize a dense rank. Long keys are copied out of the input vector.
template <class KEY>
struct RankKey {
	KEY value;
	void Assign(KEY key, AggregateInputData &) {
		value = key;
	}
};

template <>
struct RankKey<string_t> {
	string_t value;
	char *buffer;
	idx_t capacity;
	void Assign(string_t key, AggregateInputData &data) {
		if (key.IsInlined()) {
			value = key;
			return;
		}
		if (capacity < key.GetSize()) {
			capacity = NextPowerOfTwo(key.GetSize());
			buffer = char_ptr_cast(data.allocator.Allocate(capacity));
		}
		memcpy(buffer, key.GetData(), key.GetSize());
		value = string_t(buffer, key.GetSize());
	}
};

enum class Metric { SUM, COUNT, AVERAGE, STDDEV, VARIANCE };

template <class T>
struct Total {
	T sum;
	uint64_t count;
};

template <Metric M, class KEY, class RESULT>
struct KeepState {
	bool set;
	RankKey<KEY> best;
	using Payload =
	    typename std::conditional<M == Metric::STDDEV || M == Metric::VARIANCE, StddevState, Total<RESULT>>::type;
	Payload payload;

	bool Select(KEY key, AggregateInputData &data) {
		if (!set || key < best.value) {
			best.Assign(key, data);
			payload = {};
			set = true;
			return true;
		}
		return key == best.value;
	}
};

template <class T, class U>
void AddTotal(T &total, U value) {
	if constexpr (std::is_same<T, hugeint_t>::value) {
		total = Hugeint::Add(total, hugeint_t(value));
	} else {
		total += value;
	}
}

template <Metric M>
struct KeepOperation {
	static bool IgnoreNull() {
		return false;
	}

	template <class A, class B, class STATE, class OP>
	static void Operation(STATE &state, const A &value, const B &key, AggregateBinaryInput &input) {
		if (!input.right_mask.RowIsValid(input.ridx) || !state.Select(key, input.input) ||
		    !input.left_mask.RowIsValid(input.lidx)) {
			return;
		}
		auto &p = state.payload;
		if constexpr (M == Metric::STDDEV || M == Metric::VARIANCE) {
			STDDevBaseOperation::Execute(p, value);
		} else if constexpr (M == Metric::COUNT) {
			p.count += value;
		} else {
			AddTotal(p.sum, value);
			p.count++;
		}
	}

	template <class STATE, class OP>
	static void Combine(const STATE &source, STATE &target, AggregateInputData &data) {
		if (!source.set || !target.Select(source.best.value, data)) {
			return;
		}
		auto &p = target.payload;
		if constexpr (M == Metric::STDDEV || M == Metric::VARIANCE) {
			STDDevBaseOperation::Combine<StddevState, STDDevBaseOperation>(source.payload, p, data);
		} else {
			AddTotal(p.sum, source.payload.sum);
			p.count += source.payload.count;
		}
	}

	template <class T, class STATE>
	static void Finalize(STATE &state, T &result, AggregateFinalizeData &data) {
		auto &p = state.payload;
		if constexpr (M == Metric::COUNT) {
			result = NumericCast<int64_t>(p.count);
		} else if constexpr (M == Metric::STDDEV || M == Metric::VARIANCE) {
			SampleOperation<M == Metric::STDDEV>::Finalize(p, result, data);
		} else if (!p.count) {
			data.ReturnNull();
		} else if constexpr (M == Metric::AVERAGE) {
			result = p.sum / p.count;
		} else {
			result = p.sum;
		}
	}
};

unique_ptr<FunctionData> BindKeepDecimal(BindAggregateFunctionInput &input) {
	auto &type = input.GetArguments()[0]->GetReturnType();
	if (type.id() != LogicalTypeId::DECIMAL || DecimalType::GetWidth(type) > 38) {
		throw BinderException("Oracle SUM KEEP requires a fixed-width decimal");
	}
	auto result = LogicalType::DECIMAL(38, DecimalType::GetScale(type));
	auto &fn = input.GetBoundFunction();
	fn.GetArguments()[0] = result;
	fn.SetReturnType(result);
	return nullptr;
}

template <Metric M, class KEY, class A, class R>
void AddKeep(AggregateFunctionSet &functions, LogicalType key, LogicalType value, LogicalType result) {
	auto fn = AggregateFunction::BinaryAggregate<KeepState<M, KEY, R>, A, KEY, R, KeepOperation<M>>(value, key, result);
	fn.SetNullHandling(FunctionNullHandling::SPECIAL_HANDLING);
	fn.SetOrderDependent(AggregateOrderDependent::NOT_ORDER_DEPENDENT);
	fn.SetFallible();
	if (value.id() == LogicalTypeId::DECIMAL) {
		fn.SetBindCallback(BindKeepDecimal);
	}
	functions.AddFunction(std::move(fn));
}

template <Metric M, class KEY>
void AddKey(AggregateFunctionSet &functions, LogicalType key) {
	if constexpr (M == Metric::COUNT) {
		AddKeep<M, KEY, bool, int64_t>(functions, key, LogicalType::BOOLEAN, LogicalType::BIGINT);
	} else {
		AddKeep<M, KEY, double, double>(functions, key, LogicalType::DOUBLE, LogicalType::DOUBLE);
		if constexpr (M == Metric::SUM) {
			AddKeep<M, KEY, int64_t, hugeint_t>(functions, key, LogicalType::BIGINT, LogicalType::HUGEINT);
			AddKeep<M, KEY, hugeint_t, hugeint_t>(functions, key, LogicalType::HUGEINT, LogicalType::HUGEINT);
			AddKeep<M, KEY, hugeint_t, hugeint_t>(functions, key, LogicalTypeId::DECIMAL, LogicalTypeId::DECIMAL);
		}
	}
}

template <Metric M>
void RegisterKeep(ExtensionLoader &loader, const char *name) {
	AggregateFunctionSet functions {Identifier(name)};
	AddKey<M, int64_t>(functions, LogicalType::BIGINT);
	AddKey<M, string_t>(functions, LogicalType::BLOB);
	loader.RegisterFunction(std::move(functions));
}

unique_ptr<FunctionData> BindRatio(BindScalarFunctionInput &input) {
	if (input.GetArguments()[0]->IsVolatile()) {
		throw BinderException("RATIO_TO_REPORT needs a stable measure. Materialize volatile input first.");
	}
	return nullptr;
}

void Ratio(DataChunk &args, ExpressionState &, Vector &result) {
	BinaryExecutor::Execute<double, double, double>(args.data[0], args.data[1], result,
	                                                [](double x, double total) -> optional<double> {
		                                                if (total == 0) {
			                                                return nullopt;
		                                                }
		                                                return x / total;
	                                                });
}
struct BucketData : public FunctionData {
	explicit BucketData(int64_t count_p) : count(count_p) {
	}
	int64_t count;
	unique_ptr<FunctionData> Copy() const override {
		return make_uniq<BucketData>(count);
	}
	bool Equals(const FunctionData &other) const override {
		return count == other.Cast<BucketData>().count;
	}
};

template <class T>
int64_t Bucket(T value, T low, T high, int64_t count) {
	if constexpr (std::is_same<T, double>::value) {
		if (!std::isfinite(value) || !std::isfinite(low) || !std::isfinite(high)) {
			throw InvalidInputException("WIDTH_BUCKET requires finite numbers");
		}
	}
	if (low == high) {
		throw InvalidInputException("WIDTH_BUCKET requires different bounds");
	}
	bool up = low < high;
	if (up ? value < low : value > low) {
		return 0;
	}
	if (up ? value >= high : value <= high) {
		return count + 1;
	}
	if constexpr (std::is_same<T, double>::value) {
		if (!std::isfinite(high - low)) {
			low *= 0.5;
			high *= 0.5;
			value *= 0.5;
		}
		return MinValue(count, 1 + static_cast<int64_t>((value - low) / (high - low) * count));
	} else if constexpr (std::is_same<T, hugeint_t>::value) {
		auto delta = up ? Hugeint::Subtract(value, low) : Hugeint::Subtract(low, value);
		auto span = up ? Hugeint::Subtract(high, low) : Hugeint::Subtract(low, high);
		return 1 + Hugeint::Cast<int64_t>(Hugeint::Multiply(delta, hugeint_t(count)) / span);
	} else {
		// Subtraction in unsigned arithmetic covers a range crossing INT64_MIN.
		auto delta = up ? uint64_t(value) - uint64_t(low) : uint64_t(low) - uint64_t(value);
		auto span = up ? uint64_t(high) - uint64_t(low) : uint64_t(low) - uint64_t(high);
		if (delta <= NumericLimits<uint64_t>::Maximum() / uint64_t(count)) {
			return 1 + int64_t(delta * uint64_t(count) / span);
		}
		return 1 + Hugeint::Cast<int64_t>((Hugeint::Convert(delta) * count) / Hugeint::Convert(span));
	}
}

template <class T>
void WidthBucket(DataChunk &args, ExpressionState &state, Vector &result) {
	auto n = state.expr.Cast<BoundFunctionExpression>().BindInfo()->Cast<BucketData>().count;
	if (!n) {
		ConstantVector::SetNull(result, count_t(args.size()));
		return;
	}
	TernaryExecutor::Execute<T, T, T, int64_t>(
	    args.data[0], args.data[1], args.data[2], result, [&](T value, T low, T high) {
		    if constexpr (std::is_same<T, timestamp_t>::value) {
			    if (!value.IsFinite() || !low.IsFinite() || !high.IsFinite()) {
				    throw InvalidInputException("WIDTH_BUCKET requires finite datetimes");
			    }
			    return Bucket(value.value, low.value, high.value, n);
		    } else {
			    return Bucket(value, low, high, n);
		    }
	    });
}

unique_ptr<FunctionData> BindBucket(BindScalarFunctionInput &input) {
	auto count = input.GetConstant(3);
	auto n = count.IsNull() ? 0 : count.GetValue<double>();
	if (!count.IsNull() && (!(n >= 1 && n <= 2147483647) || std::floor(n) != n)) {
		throw BinderException("WIDTH_BUCKET requires a positive integer bucket count");
	}
	return make_uniq<BucketData>(int64_t(n));
}

void ResolveBucket(ResolveScalarFunctionTypesInput &input) {
	auto &fn = input.GetBoundFunction();
	LogicalType common = LogicalType::SQLNULL;
	for (idx_t i = 0; i < 3; i++) {
		auto &type = input.GetArguments()[i]->GetReturnType();
		if (type.id() == LogicalTypeId::UNKNOWN) {
			throw ParameterNotResolvedException();
		}
		if (type.id() != LogicalTypeId::VARCHAR) {
			common = LogicalType::MaxLogicalType(input.GetClientContext(), common, type);
		}
	}
	if (common.id() == LogicalTypeId::DATE || common.id() == LogicalTypeId::TIMESTAMP ||
	    common.id() == LogicalTypeId::TIMESTAMP_SEC || common.id() == LogicalTypeId::TIMESTAMP_MS ||
	    common.id() == LogicalTypeId::TIMESTAMP_TZ) {
		common = LogicalType::TIMESTAMP;
		fn.SetFunctionCallback(WidthBucket<timestamp_t>);
	} else if (common.id() == LogicalTypeId::DECIMAL) {
		auto width = DecimalType::GetWidth(common);
		if (width > 38) {
			throw BinderException("WIDTH_BUCKET supports decimals up to 38 digits");
		}
		common = LogicalType::DECIMAL(width <= 18 ? 18 : 38, DecimalType::GetScale(common));
		fn.SetFunctionCallback(width <= 18 ? WidthBucket<int64_t> : WidthBucket<hugeint_t>);
	} else if (common.IsIntegral()) {
		bool wide = common.id() == LogicalTypeId::HUGEINT || common.id() == LogicalTypeId::UBIGINT ||
		            common.id() == LogicalTypeId::UHUGEINT;
		common = wide ? LogicalType::HUGEINT : LogicalType::BIGINT;
		fn.SetFunctionCallback(wide ? WidthBucket<hugeint_t> : WidthBucket<int64_t>);
	} else if (common.IsNumeric() || common.id() == LogicalTypeId::SQLNULL) {
		common = LogicalType::DOUBLE;
	} else {
		throw BinderException("WIDTH_BUCKET expects numeric or datetime arguments");
	}
	for (idx_t i = 0; i < 3; i++) {
		fn.GetArguments()[i] = common;
	}
}
} // namespace

void RegisterOracleAnalytics(ExtensionLoader &loader) {
	loader.RegisterFunction(OracleNthLast());
	RegisterSample<true>(loader, "__ora_stddev");
	RegisterSample<false>(loader, "__ora_variance");
	RegisterKeep<Metric::SUM>(loader, "__ora_keep_sum");
	RegisterKeep<Metric::COUNT>(loader, "__ora_keep_count");
	RegisterKeep<Metric::AVERAGE>(loader, "__ora_keep_avg");
	RegisterKeep<Metric::STDDEV>(loader, "__ora_keep_stddev");
	RegisterKeep<Metric::VARIANCE>(loader, "__ora_keep_variance");
	ScalarFunction ratio(Identifier("__ora_ratio"), vector<LogicalType> {LogicalType::DOUBLE, LogicalType::DOUBLE},
	                     LogicalType::DOUBLE, Ratio, BindRatio);
	ratio.SetNullHandling(FunctionNullHandling::SPECIAL_HANDLING);
	loader.RegisterFunction(std::move(ratio));
	ScalarFunction bucket(
	    Identifier("width_bucket"),
	    vector<LogicalType> {LogicalType::ANY, LogicalType::ANY, LogicalType::ANY, LogicalType::DOUBLE},
	    LogicalType::BIGINT, WidthBucket<double>, BindBucket);
	bucket.SetFallible();
	bucket.SetResolveTypesCallback(ResolveBucket);
	loader.RegisterFunction(std::move(bucket));
}
} // namespace duckdb
