#include "../python/py_equal.h"
#include <zx.h>

/* Python's itertools. Every function gives an iterator that takes one item of its
 * source at a time, so sources may be endless. The records of an iterator are its
 * state; `context` holds Python's `+`, or nothing for other languages. */

/* --- sources --- */

static int has_method(Value value, const char *name) {
  return !py_absent(value) &&
         zx_equal(zxv_typeof(zxv_get(value, zxv_string(name))), "function");
}

/* An iterator over VALUE. A list is read while it is walked, as in Python. */
static Value open_source(Value value) {
  if (zxv_is_array(value)) {
    return zx_props("list", value, "at", 0);
  }
  if (!zxv_is_string(value) && has_method(value, "__iter__")) {
    value = zx_method(value, "__iter__");
    if (zxv_is_array(value)) {
      return zx_props("list", value, "at", 0);
    }
  }
  if (!zxv_is_string(value) &&
      (has_method(value, "next") || has_method(value, "__next__"))) {
    return value;
  }
  if (py_absent(value) || py_is_real(value) || py_is_bigint(value)) {
    py_throw_val("TypeError",
                 zx_join("'", py_type_name(value), "' object is not iterable"));
  }
  return zx_props("list", py_to_array(value), "at", 0);
}

static Value call_next(Value source, Value args) {
  (void)args;
  return zx_method(source, "__next__");
}

/* The next item in *ITEM, or 0 at the end. */
static int take(Value source, Value *item) {
  Value list = zx_get(source, "list");
  if (zxv_is_array(list)) {
    double at = zx_number(zx_get(source, "at"));
    if (at >= zx_length(list)) {
      return 0;
    }
    zx_set(source, "at", at + 1);
    *item = zx_get(list, at);
    return 1;
  }
  if (has_method(source, "__next__")) {
    Value outcome = zxv_protect(zxv_bind(call_next, source));
    *item = zx_get(outcome, 1);
    if (zx_truth(zx_get(outcome, 0))) {
      return 1;
    }
    if (!py_absent(*item) && zx_equal(zx_get(*item, "kind"), "StopIteration")) {
      return 0;
    }
    zxv_throw(*item);
  }
  Value step = zx_method(source, "next");
  if (zx_truth(zx_get(step, "done"))) {
    return 0;
  }
  *item = zx_get(step, "value");
  return 1;
}

/* All items of VALUE as a new array. */
static Value collect(Value value) {
  Value source = open_source(value), items = zx_array(), item;
  while (take(source, &item)) {
    zxv_append(items, item);
  }
  return items;
}

static Value end(void) {
  return zx_props("done", zx_bool(1), "value", zx_undefined());
}

static Value give(Value item) {
  return zx_props("done", zx_bool(0), "value", item);
}

static Value give_tuple(Value items) {
  return give(py_tuple_from_array(items));
}

static Value iter_self(Value self, Value args) {
  (void)args;
  return self;
}

static Value make_iterator(const char *name, Value (*next)(Value, Value), Value state) {
  Value it = zx_props("$iteratorName", name, "next", zxv_bind(next, state));
  zx_set(it, "__iter__", zxv_bind(iter_self, it));
  return it;
}

/* --- arguments --- */

/* A whole number, also from __index__, or 0 when VALUE is none. */
static int whole(Value value, double *number) {
  if (has_method(value, "__index__")) {
    value = zx_method(value, "__index__");
  }
  if (py_is_bigint(value)) {
    *number = INFINITY;
    return 1;
  }
  if (py_absent(value) || !py_is_real(value) || py_is_float(value)) {
    return 0;
  }
  *number = zx_number(value);
  return 1;
}

static double index_argument(Value value) {
  double number = 0;
  if (!whole(value, &number)) {
    py_throw_val("TypeError", zx_join("'", py_type_name(value),
                                      "' object cannot be interpreted as an integer"));
  }
  return number;
}

static Value add(Value plus, Value left, Value right) {
  if (py_absent(plus)) {
    return zx(zx_number(left) + zx_number(right));
  }
  return zxv_call2(plus, left, right);
}

/* --- endless iterators --- */

static Value count_next(Value state, Value args) {
  (void)args;
  Value value = zx_get(state, "value");
  zx_set(state, "value", add(zx_get(state, "plus"), value, zx_get(state, "step")));
  return give(value);
}

static int is_numeric(Value value) {
  return !py_absent(value) &&
         (py_is_real(value) || py_is_bigint(value) || has_method(value, "__add__"));
}

static Value it_count(Value plus, Value args) {
  Value kw;
  size_t n = py_split_args(args, &kw);
  Value start = py_arg(args, n, 0, kw, "start", zx(0));
  Value step = py_arg(args, n, 1, kw, "step", zx(1));
  if (!is_numeric(start) || !is_numeric(step)) {
    py_throw("TypeError", "a number is required");
  }
  return make_iterator("count", count_next,
                       zx_props("value", start, "step", step, "plus", plus));
}

static Value cycle_next(Value state, Value args) {
  (void)args;
  Value saved = zx_get(state, "saved"), item;
  if (!zx_truth(zx_get(state, "ended"))) {
    if (take(zx_get(state, "source"), &item)) {
      zxv_append(saved, item);
      return give(item);
    }
    zx_set(state, "ended", zx_bool(1));
  }
  if (!zx_length(saved)) {
    return end();
  }
  double at = zx_number(zx_get(state, "at"));
  zx_set(state, "at", at + 1 < zx_length(saved) ? at + 1 : 0);
  return give(zx_get(saved, at));
}

static Value it_cycle(Value context, Value args) {
  (void)context;
  return make_iterator("cycle", cycle_next,
                       zx_props("source", open_source(zx_get(args, 0)), "saved",
                                zx_array(), "ended", zx_bool(0), "at", 0));
}

static Value repeat_next(Value state, Value args) {
  (void)args;
  double left = zx_number(zx_get(state, "left"));
  if (left <= 0) {
    return end();
  }
  zx_set(state, "left", left - 1);
  return give(zx_get(state, "value"));
}

static Value it_repeat(Value context, Value args) {
  (void)context;
  Value kw;
  size_t n = py_split_args(args, &kw);
  Value value = py_require_arg(args, n, 0, kw, "object");
  Value times = py_arg(args, n, 1, kw, "times", zx_undefined());
  double left = zx_equal(times, zx_undefined()) ? INFINITY : index_argument(times);
  return make_iterator("repeat", repeat_next, zx_props("value", value, "left", left));
}

/* --- iterators over sources --- */

static Value islice_next(Value state, Value args) {
  (void)args;
  Value source = zx_get(state, "source"), item;
  double seen = zx_number(zx_get(state, "seen")),
         next = zx_number(zx_get(state, "next"));
  double stop = zx_number(zx_get(state, "stop"));
  for (; seen < next; seen++) {
    if (!take(source, &item)) {
      zx_set(state, "stop", 0);
      return end();
    }
  }
  zx_set(state, "seen", seen);
  if (seen >= stop || !take(source, &item)) {
    zx_set(state, "stop", 0);
    return end();
  }
  zx_set(state, "seen", seen + 1);
  zx_set(state, "next", fmin(next + zx_number(zx_get(state, "step")), stop));
  return give(item);
}

static double slice_bound(Value value, double fallback, double least,
                          const char *message) {
  double number = fallback;
  if (!py_absent(value) && (!whole(value, &number) || number < least)) {
    py_throw("ValueError", message);
  }
  return number;
}

static Value it_islice(Value context, Value args) {
  (void)context;
  const char *bound =
      "Indices for islice() must be None or an integer: 0 <= x <= sys.maxsize.";
  const char *last =
      "Stop argument for islice() must be None or an integer: 0 <= x <= sys.maxsize.";
  Value kw;
  size_t n = py_split_args(args, &kw);
  if (n < 2 || n > 4) {
    py_throw_val("TypeError",
                 zx_join("islice expected at ", n < 2 ? "least 2" : "most 4",
                         " arguments, got ", py_digits((double)n)));
  }
  double start = 0, step = 1;
  double stop = slice_bound(zx_get(args, n == 2 ? 1 : 2), INFINITY, 0, last);
  if (n > 2) {
    start = slice_bound(zx_get(args, 1), 0, 0, bound);
  }
  if (n > 3) {
    step = slice_bound(zx_get(args, 3), 1, 1,
                       "Step for islice() must be a positive integer or None.");
  }
  return make_iterator("islice", islice_next,
                       zx_props("source", open_source(zx_get(args, 0)), "seen", 0,
                                "next", start, "stop", stop, "step", step));
}

static Value chain_next(Value state, Value args) {
  (void)args;
  for (;;) {
    Value item, current = zx_get(state, "current");
    if (py_absent(current)) {
      if (!take(zx_get(state, "sources"), &item)) {
        return end();
      }
      current = open_source(item);
      zx_set(state, "current", current);
    }
    if (take(current, &item)) {
      return give(item);
    }
    zx_set(state, "current", zx_undefined());
  }
}

static Value it_chain(Value context, Value args) {
  (void)context;
  return make_iterator(
      "chain", chain_next,
      zx_props("sources", open_source(args), "current", zx_undefined()));
}

static Value it_chain_from_iterable(Value context, Value args) {
  (void)context;
  return make_iterator(
      "chain", chain_next,
      zx_props("sources", open_source(zx_get(args, 0)), "current", zx_undefined()));
}

static Value accumulate_next(Value state, Value args) {
  (void)args;
  Value total = zx_get(state, "total"), initial = zx_get(state, "initial"), item;
  if (!zx_equal(initial, zx_undefined())) {
    zx_set(state, "initial", zx_undefined());
    zx_set(state, "total", initial);
    return give(initial);
  }
  if (!take(zx_get(state, "source"), &item)) {
    return end();
  }
  Value function = zx_get(state, "function");
  if (!zx_equal(total, zx_undefined())) {
    item = py_absent(function) ? add(zx_get(state, "plus"), total, item)
                               : zxv_call2(function, total, item);
  }
  zx_set(state, "total", item);
  return give(item);
}

static Value it_accumulate(Value plus, Value args) {
  Value kw;
  size_t n = py_split_args(args, &kw);
  Value initial = py_arg(args, n, 2, kw, "initial", zx_undefined());
  if (py_absent(initial)) {
    initial = zx_undefined();
  }
  return make_iterator(
      "accumulate", accumulate_next,
      zx_props("source", open_source(py_require_arg(args, n, 0, kw, "iterable")),
               "function", py_arg(args, n, 1, kw, "func", zx_null()), "initial",
               initial, "total", zx_undefined(), "plus", plus));
}

static Value compress_next(Value state, Value args) {
  (void)args;
  Value item, keep;
  while (take(zx_get(state, "source"), &item) &&
         take(zx_get(state, "selectors"), &keep)) {
    if (py_truth(keep)) {
      return give(item);
    }
  }
  return end();
}

static Value it_compress(Value context, Value args) {
  (void)context;
  Value kw;
  size_t n = py_split_args(args, &kw);
  return make_iterator(
      "compress", compress_next,
      zx_props("source", open_source(py_require_arg(args, n, 0, kw, "data")),
               "selectors", open_source(py_require_arg(args, n, 1, kw, "selectors"))));
}

/* A function and an iterable: dropwhile, takewhile, filterfalse and starmap. */
static Value over(const char *name, Value (*next)(Value, Value), Value args) {
  if (zx_length(args) != 2) {
    py_throw_val("TypeError", zx_join(name, " expected 2 arguments, got ",
                                      py_digits(zx_length(args))));
  }
  return make_iterator(name, next,
                       zx_props("function", zx_get(args, 0), "source",
                                open_source(zx_get(args, 1)), "settled", zx_bool(0)));
}

static Value dropwhile_next(Value state, Value args) {
  (void)args;
  Value item;
  while (take(zx_get(state, "source"), &item)) {
    if (zx_truth(zx_get(state, "settled"))) {
      return give(item);
    }
    if (!py_truth(zxv_call1(zx_get(state, "function"), item))) {
      zx_set(state, "settled", zx_bool(1));
      return give(item);
    }
  }
  return end();
}

static Value it_dropwhile(Value context, Value args) {
  (void)context;
  return over("dropwhile", dropwhile_next, args);
}

static Value takewhile_next(Value state, Value args) {
  (void)args;
  Value item;
  if (zx_truth(zx_get(state, "settled")) || !take(zx_get(state, "source"), &item)) {
    return end();
  }
  if (py_truth(zxv_call1(zx_get(state, "function"), item))) {
    return give(item);
  }
  zx_set(state, "settled", zx_bool(1));
  return end();
}

static Value it_takewhile(Value context, Value args) {
  (void)context;
  return over("takewhile", takewhile_next, args);
}

static Value filterfalse_next(Value state, Value args) {
  (void)args;
  Value function = zx_get(state, "function"), item;
  while (take(zx_get(state, "source"), &item)) {
    if (!py_truth(py_absent(function) ? item : zxv_call1(function, item))) {
      return give(item);
    }
  }
  return end();
}

static Value it_filterfalse(Value context, Value args) {
  (void)context;
  return over("filterfalse", filterfalse_next, args);
}

static Value starmap_next(Value state, Value args) {
  (void)args;
  Value item;
  if (!take(zx_get(state, "source"), &item)) {
    return end();
  }
  return give(zxv_call(zx_get(state, "function"), collect(item)));
}

static Value it_starmap(Value context, Value args) {
  (void)context;
  return over("starmap", starmap_next, args);
}

static Value zip_longest_next(Value state, Value args) {
  (void)args;
  Value sources = zx_get(state, "sources"), row = zx_array(), item;
  double open = zx_number(zx_get(state, "open"));
  for (int i = 0; i < zx_length(sources) && open; i++) {
    Value source = zx_get(sources, i);
    item = zx_get(state, "fill");
    if (!py_absent(source) && !take(source, &item)) {
      zx_set(sources, i, zx_null());
      open--;
    }
    zxv_append(row, item);
  }
  zx_set(state, "open", open);
  return open ? give_tuple(row) : end();
}

static Value open_all(Value args, size_t count) {
  Value sources = zx_array();
  for (size_t i = 0; i < count; i++) {
    zxv_append(sources, open_source(zx_get(args, (double)i)));
  }
  return sources;
}

static Value it_zip_longest(Value context, Value args) {
  (void)context;
  Value kw;
  size_t n = py_split_args(args, &kw);
  return make_iterator("zip_longest", zip_longest_next,
                       zx_props("sources", open_all(args, n), "open", (double)n, "fill",
                                py_arg(args, n, n, kw, "fillvalue", zx_null())));
}

static Value pairwise_next(Value state, Value args) {
  (void)args;
  Value source = zx_get(state, "source"), before = zx_get(state, "before"), item;
  if (zx_equal(before, zx_undefined()) && !take(source, &before)) {
    return end();
  }
  if (!take(source, &item)) {
    zx_set(state, "source", open_source(zx_array()));
    return end();
  }
  zx_set(state, "before", item);
  return give_tuple(zx_list(before, item));
}

static Value it_pairwise(Value context, Value args) {
  (void)context;
  return make_iterator(
      "pairwise", pairwise_next,
      zx_props("source", open_source(zx_get(args, 0)), "before", zx_undefined()));
}

static Value batched_next(Value state, Value args) {
  (void)args;
  Value batch = zx_array(), item;
  double size = zx_number(zx_get(state, "size"));
  while (zx_length(batch) < size && take(zx_get(state, "source"), &item)) {
    zxv_append(batch, item);
  }
  if (!zx_length(batch)) {
    return end();
  }
  if (zx_length(batch) < size && zx_truth(zx_get(state, "strict"))) {
    py_throw("ValueError", "batched(): incomplete batch");
  }
  return give_tuple(batch);
}

static Value it_batched(Value context, Value args) {
  (void)context;
  Value kw;
  size_t n = py_split_args(args, &kw);
  Value source = py_require_arg(args, n, 0, kw, "iterable");
  double size = index_argument(py_require_arg(args, n, 1, kw, "n"));
  if (size < 1) {
    py_throw("ValueError", "n must be at least one");
  }
  int strict = py_truth(py_arg(args, n, 2, kw, "strict", zx_bool(0)));
  return make_iterator(
      "batched", batched_next,
      zx_props("source", open_source(source), "size", size, "strict", zx_bool(strict)));
}

/* --- groupby ---
 * A group reads from the iterator that made it, and ends when that moves on. */

static int group_step(Value state) {
  Value item, function = zx_get(state, "function");
  if (!take(zx_get(state, "source"), &item)) {
    zx_set(state, "ended", zx_bool(1));
    return 0;
  }
  zx_set(state, "key", zx_list(py_absent(function) ? item : zxv_call1(function, item)));
  zx_set(state, "item", zx_list(item));
  return 1;
}

static Value group_next(Value group, Value args) {
  (void)args;
  Value state = zx_get(group, "from"), item = zx_get(state, "item");
  if (!zx_equal(zx_get(state, "group"), zx_get(group, "number")) ||
      zx_truth(zx_get(state, "ended"))) {
    return end();
  }
  if (py_absent(item)) {
    if (!group_step(state)) {
      return end();
    }
    item = zx_get(state, "item");
  }
  if (!py_equal(zx_get(group, "key"), zx_get(zx_get(state, "key"), 0))) {
    return end();
  }
  zx_set(state, "item", zx_null());
  return give(zx_get(item, 0));
}

static Value groupby_next(Value state, Value args) {
  (void)args;
  double number = zx_number(zx_get(state, "group")) + 1;
  zx_set(state, "group", number);
  Value last = zx_get(state, "last");
  while (py_absent(zx_get(state, "key")) ||
         (!py_absent(last) &&
          py_equal(zx_get(zx_get(state, "key"), 0), zx_get(last, 0)))) {
    if (!group_step(state)) {
      return end();
    }
  }
  Value key = zx_get(state, "key");
  zx_set(state, "last", key);
  key = zx_get(key, 0);
  return give_tuple(zx_list(
      key, make_iterator("_grouper", group_next,
                         zx_props("from", state, "number", number, "key", key))));
}

static Value it_groupby(Value context, Value args) {
  (void)context;
  Value kw;
  size_t n = py_split_args(args, &kw);
  return make_iterator(
      "groupby", groupby_next,
      zx_props("source", open_source(py_require_arg(args, n, 0, kw, "iterable")),
               "function", py_arg(args, n, 1, kw, "key", zx_null()), "group", 0, "key",
               zx_null(), "last", zx_null(), "item", zx_null(), "ended", zx_bool(0)));
}

/* --- selections ---
 * `at` holds the positions in the pools of the next result, or nothing at the end. */

static Value picked(Value pools, Value at) {
  Value row = zx_array();
  for (int i = 0; i < zx_length(at); i++) {
    zxv_append(row, zx_get(zx_get(pools, i), zx_get(at, i)));
  }
  return give_tuple(row);
}

static Value product_next(Value state, Value args) {
  (void)args;
  Value pools = zx_get(state, "pools"), at = zx_get(state, "at");
  if (py_absent(at)) {
    return end();
  }
  Value result = picked(pools, at);
  int i = (int)zx_length(at) - 1;
  for (; i >= 0; i--) {
    double next = zx_number(zx_get(at, i)) + 1;
    if (next < zx_length(zx_get(pools, i))) {
      zx_set(at, i, next);
      return result;
    }
    zx_set(at, i, 0);
  }
  zx_set(state, "at", zx_null());
  return result;
}

static Value it_product(Value context, Value args) {
  (void)context;
  Value kw;
  size_t n = py_split_args(args, &kw);
  double repeat = index_argument(py_arg(args, n, n, kw, "repeat", zx(1)));
  if (repeat < 0) {
    py_throw("ValueError", "repeat argument cannot be negative");
  }
  Value once = zx_array(), pools = zx_array(), at = zx_array();
  int empty = 0;
  for (size_t i = 0; i < n; i++) {
    zxv_append(once, collect(zx_get(args, (double)i)));
  }
  for (double r = 0; r < repeat; r++) {
    for (size_t i = 0; i < n; i++) {
      Value pool = zx_get(once, (double)i);
      empty |= !zx_length(pool);
      zxv_append(pools, pool);
      zxv_append(at, zx(0));
    }
  }
  return make_iterator("product", product_next,
                       zx_props("pools", pools, "at", empty ? zx_null() : at));
}

/* The row of positions AT in one pool. */
static Value chosen(Value pool, Value at, int size) {
  Value row = zx_array();
  for (int i = 0; i < size; i++) {
    zxv_append(row, zx_get(pool, zx_get(at, i)));
  }
  return give_tuple(row);
}

static Value combinations_next(Value state, Value args) {
  (void)args;
  Value pool = zx_get(state, "pool"), at = zx_get(state, "at");
  if (py_absent(at)) {
    return end();
  }
  int size = (int)zx_length(at), again = zx_truth(zx_get(state, "again"));
  double length = zx_length(pool);
  Value result = chosen(pool, at, size);
  int i = size - 1;
  while (i >= 0 &&
         zx_number(zx_get(at, i)) == length - 1 - (again ? 0 : size - 1 - i)) {
    i--;
  }
  if (i < 0) {
    zx_set(state, "at", zx_null());
    return result;
  }
  double next = zx_number(zx_get(at, i)) + 1;
  for (; i < size; i++) {
    zx_set(at, i, next);
    next += again ? 0 : 1;
  }
  return result;
}

static Value combinations(const char *name, Value args, int again) {
  Value kw;
  size_t n = py_split_args(args, &kw);
  Value pool = collect(py_require_arg(args, n, 0, kw, "iterable")), at = zx_array();
  double size = index_argument(py_require_arg(args, n, 1, kw, "r"));
  if (size < 0) {
    py_throw("ValueError", "r must be non-negative");
  }
  int none = again ? !zx_length(pool) && size > 0 : size > zx_length(pool);
  for (double i = 0; i < size && !none; i++) {
    zxv_append(at, zx(again ? 0 : i));
  }
  return make_iterator(
      name, combinations_next,
      zx_props("pool", pool, "at", none ? zx_null() : at, "again", zx_bool(again)));
}

static Value it_combinations(Value context, Value args) {
  (void)context;
  return combinations("combinations", args, 0);
}

static Value it_combinations_with_replacement(Value context, Value args) {
  (void)context;
  return combinations("combinations_with_replacement", args, 1);
}

/* `at` is an order of the whole pool, `turns` the turns left at each place. */
static Value permutations_next(Value state, Value args) {
  (void)args;
  Value pool = zx_get(state, "pool"), at = zx_get(state, "at"),
        turns = zx_get(state, "turns");
  if (py_absent(at)) {
    return end();
  }
  int size = (int)zx_length(turns), length = (int)zx_length(at);
  Value result = chosen(pool, at, size);
  for (int i = size - 1; i >= 0; i--) {
    double left = zx_number(zx_get(turns, i)) - 1;
    if (left > 0) {
      int other = length - (int)left;
      Value swapped = zx_get(at, i);
      zx_set(turns, i, left);
      zx_set(at, i, zx_get(at, other));
      zx_set(at, other, swapped);
      return result;
    }
    Value first = zx_get(at, i);
    for (int j = i; j + 1 < length; j++) {
      zx_set(at, j, zx_get(at, j + 1));
    }
    zx_set(at, length - 1, first);
    zx_set(turns, i, length - i);
  }
  zx_set(state, "at", zx_null());
  return result;
}

static Value it_permutations(Value context, Value args) {
  (void)context;
  Value kw;
  size_t n = py_split_args(args, &kw);
  Value pool = collect(py_require_arg(args, n, 0, kw, "iterable"));
  Value wanted = py_arg(args, n, 1, kw, "r", zx_null()), at = zx_array(),
        turns = zx_array();
  double length = zx_length(pool);
  double size = py_absent(wanted) ? length : index_argument(wanted);
  if (size < 0) {
    py_throw("ValueError", "r must be non-negative");
  }
  for (double i = 0; i < length; i++) {
    zxv_append(at, zx(i));
  }
  for (double i = 0; i < size && size <= length; i++) {
    zxv_append(turns, zx(length - i));
  }
  return make_iterator(
      "permutations", permutations_next,
      zx_props("pool", pool, "at", size > length ? zx_null() : at, "turns", turns));
}

/* --- tee ---
 * Each reader owns its position. Drop the consumed prefix as soon as the
 * slowest reader advances, so unbounded sources need only the lag in memory. */

static Value tee_next(Value reader, Value args) {
  (void)args;
  Value shared = zx_get(reader, "shared"), queue = zx_get(shared, "queue"),
        positions = zx_get(shared, "positions");
  int id = (int)zx_number(zx_get(reader, "id"));
  double first = zx_number(zx_get(shared, "base"));
  double pos = zx_number(zx_get(positions, id));
  if (pos >= first + zx_length(queue)) {
    Value item;
    if (!take(zx_get(shared, "source"), &item)) {
      return end();
    }
    zxv_append(queue, item);
  }
  Value value = zx_get(queue, pos - first);
  zx_set(positions, id, pos + 1);
  double low = pos + 1;
  for (int i = 0; i < zx_length(positions); i++) {
    if (zx_number(zx_get(positions, i)) < low) {
      low = zx_number(zx_get(positions, i));
    }
  }
  if (low > first) {
    zxv_splice(queue, 0, low - first, zx_undefined());
    zx_set(shared, "base", low);
  }
  return give(value);
}

static Value it_tee(Value context, Value args) {
  (void)context;
  Value positions = zx_array(), out = zx_array();
  double n = zx_length(args) > 1 ? index_argument(zx_get(args, 1)) : 2;
  if (n < 0) {
    py_throw("ValueError", "n must be >= 0");
  }
  Value shared = zx_props("source", open_source(zx_get(args, 0)), "queue", zx_array(),
                          "positions", positions, "base", 0);
  for (int i = 0; i < n; i++) {
    zx_set(positions, i, 0);
    zx_set(out, i,
           make_iterator("_tee", tee_next, zx_props("shared", shared, "id", i)));
  }
  return py_tuple_from_array(out);
}

/* --- exports --- */

/* Other languages get the items of a finite iterator as an array, and the items of
 * each group of groupby too. */
static Value listed(Value make, Value args) {
  return collect(zxv_call(make, args));
}

static Value listed_groups(Value make, Value args) {
  Value it = zxv_call(make, args), groups = zx_array(), item;
  while (take(it, &item)) {
    zx_set(item, 1, collect(zx_get(item, 1)));
    zxv_append(groups, item);
  }
  return groups;
}

/* The functions of Python, which adds by PLUS. */
static Value python(Value context, Value args) {
  (void)context;
  Value result = zx_object(), plus = zx_get(args, 0);
  zx_set(result, "tee", zxv_bind(it_tee, zx_undefined()));
  zx_set(result, "chain", zxv_bind(it_chain, zx_undefined()));
  zx_set(result, "count", zxv_bind(it_count, plus));
  zx_set(result, "cycle", zxv_bind(it_cycle, zx_undefined()));
  zx_set(result, "repeat", zxv_bind(it_repeat, zx_undefined()));
  zx_set(result, "islice", zxv_bind(it_islice, zx_undefined()));
  zx_set(result, "accumulate", zxv_bind(it_accumulate, plus));
  zx_set(result, "compress", zxv_bind(it_compress, zx_undefined()));
  zx_set(result, "dropwhile", zxv_bind(it_dropwhile, zx_undefined()));
  zx_set(result, "takewhile", zxv_bind(it_takewhile, zx_undefined()));
  zx_set(result, "filterfalse", zxv_bind(it_filterfalse, zx_undefined()));
  zx_set(result, "starmap", zxv_bind(it_starmap, zx_undefined()));
  zx_set(result, "zip_longest", zxv_bind(it_zip_longest, zx_undefined()));
  zx_set(result, "product", zxv_bind(it_product, zx_undefined()));
  zx_set(result, "permutations", zxv_bind(it_permutations, zx_undefined()));
  zx_set(result, "combinations", zxv_bind(it_combinations, zx_undefined()));
  zx_set(result, "combinations_with_replacement",
         zxv_bind(it_combinations_with_replacement, zx_undefined()));
  zx_set(result, "pairwise", zxv_bind(it_pairwise, zx_undefined()));
  zx_set(result, "batched", zxv_bind(it_batched, zx_undefined()));
  zx_set(result, "groupby", zxv_bind(it_groupby, zx_undefined()));
  zx_set(zx_get(result, "chain"), "from_iterable",
         zxv_bind(it_chain_from_iterable, zx_undefined()));
  return result;
}

static Value finite(Value (*make)(Value, Value)) {
  return zxv_bind(listed, zxv_bind(make, zx_undefined()));
}

static void zx_module_init(void) {
  Value chain = finite(it_chain);
  zx_set(chain, "from_iterable", finite(it_chain_from_iterable));
  zxv_export("chain", chain);
  zxv_export("tee", zxv_bind(it_tee, zx_undefined()));
  zxv_export("count", zxv_bind(it_count, zx_undefined()));
  zxv_export("cycle", zxv_bind(it_cycle, zx_undefined()));
  zxv_export("repeat", zxv_bind(it_repeat, zx_undefined()));
  zxv_export("islice", finite(it_islice));
  zxv_export("accumulate", finite(it_accumulate));
  zxv_export("compress", finite(it_compress));
  zxv_export("dropwhile", finite(it_dropwhile));
  zxv_export("takewhile", finite(it_takewhile));
  zxv_export("filterfalse", finite(it_filterfalse));
  zxv_export("starmap", finite(it_starmap));
  zxv_export("zip_longest", finite(it_zip_longest));
  zxv_export("product", finite(it_product));
  zxv_export("permutations", finite(it_permutations));
  zxv_export("combinations", finite(it_combinations));
  zxv_export("combinations_with_replacement", finite(it_combinations_with_replacement));
  zxv_export("pairwise", finite(it_pairwise));
  zxv_export("batched", finite(it_batched));
  zxv_export("groupby", zxv_bind(listed_groups, zxv_bind(it_groupby, zx_undefined())));
  zxv_export("_python", zxv_bind(python, zx_undefined()));
}
