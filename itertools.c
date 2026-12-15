#include "../python/py_common.h"
#include <zx.h>

/* Lazy iterator constructor helpers + finite combinators in portable C99. */

static zx_value iter_self(zx_value self, zx_value args) {
  (void)args;
  return self;
}

static zx_value make_lazy_iter(zx_value (*next_fn)(zx_value, zx_value),
                               zx_value state) {
  zx_value it = zxv_record("_st", state);
  zxv_set(it, zxv_string("next"), zxv_bind(next_fn, state));
  zxv_set(it, zxv_string("__iter__"), zxv_bind(iter_self, it));
  return it;
}

static zx_value count_next(zx_value st, zx_value args) {
  (void)args;
  double cur = zxv_as_number(zxv_get(st, zxv_string("cur")));
  double step = zxv_as_number(zxv_get(st, zxv_string("step")));
  zxv_set(st, zxv_string("cur"), zxv_number(cur + step));
  return zxv_record("done", zxv_boolean(0), "value", zxv_number(cur));
}

static zx_value it_count(zx_value ctx, zx_value args) {
  (void)ctx;
  zx_value kw;
  size_t n = py_split_args(args, &kw);
  double start = zxv_as_number(py_arg(args, n, 0, kw, "start", zxv_number(0)));
  double step = zxv_as_number(py_arg(args, n, 1, kw, "step", zxv_number(1)));
  return make_lazy_iter(count_next,
                        zxv_record("cur", zxv_number(start), "step", zxv_number(step)));
}

static zx_value cycle_next(zx_value st, zx_value args) {
  (void)args;
  zx_value arr = zxv_get(st, zxv_string("arr"));
  size_t len = (size_t)zxv_length(arr);
  if (len == 0) {
    return zxv_record("done", zxv_boolean(1), "value", zxv_undefined());
  }
  size_t i = (size_t)zxv_as_number(zxv_get(st, zxv_string("i")));
  zx_value v = zxv_get(arr, zxv_number((double)i));
  zxv_set(st, zxv_string("i"), zxv_number((double)((i + 1) % len)));
  return zxv_record("done", zxv_boolean(0), "value", v);
}

static zx_value it_cycle(zx_value ctx, zx_value args) {
  (void)ctx;
  zx_value arr = py_to_array(zxv_get(args, zxv_number(0)));
  return make_lazy_iter(cycle_next, zxv_record("arr", arr, "i", zxv_number(0)));
}

static zx_value repeat_next(zx_value st, zx_value args) {
  (void)args;
  int rem = (int)zxv_as_number(zxv_get(st, zxv_string("rem")));
  if (rem == 0) {
    return zxv_record("done", zxv_boolean(1), "value", zxv_undefined());
  }
  if (rem > 0) {
    zxv_set(st, zxv_string("rem"), zxv_number((double)(rem - 1)));
  }
  return zxv_record("done", zxv_boolean(0), "value", zxv_get(st, zxv_string("val")));
}

static zx_value it_repeat(zx_value ctx, zx_value args) {
  (void)ctx;
  zx_value kw;
  size_t n = py_split_args(args, &kw);
  zx_value val = py_require_arg(args, n, 0, kw, "object");
  zx_value times_v = py_arg(args, n, 1, kw, "times", zxv_null());
  int times = py_absent(times_v) ? -1 : (int)zxv_as_number(times_v);
  if (!py_absent(times_v) && times < 0) {
    times = 0;
  }
  return make_lazy_iter(repeat_next,
                        zxv_record("val", val, "rem", zxv_number((double)times)));
}

static zx_value it_islice(zx_value ctx, zx_value args) {
  (void)ctx;
  zx_value kw;
  size_t n = py_split_args(args, &kw);
  zx_value src = py_require_arg(args, n, 0, kw, "iterable");
  size_t start = 0, stop = 0, step = 1;
  int has_stop = 1;
  if (n == 2) {
    zx_value s = zxv_get(args, zxv_number(1));
    if (py_absent(s)) {
      has_stop = 0;
    } else {
      stop = (size_t)zxv_as_number(s);
    }
  } else {
    start = (size_t)zxv_as_number(zxv_get(args, zxv_number(1)));
    zx_value s = zxv_get(args, zxv_number(2));
    if (py_absent(s)) {
      has_stop = 0;
    } else {
      stop = (size_t)zxv_as_number(s);
    }
    if (n >= 4 && !py_absent(zxv_get(args, zxv_number(3)))) {
      step = (size_t)zxv_as_number(zxv_get(args, zxv_number(3)));
      if (step == 0) {
        py_throw("ValueError", "Step for islice() must be a positive integer or None.");
      }
    }
  }
  zx_value out = zxv_array();
  size_t oidx = 0;
  if (!py_absent(src) &&
      zxv_equal(zxv_typeof(zxv_get(src, zxv_string("next"))), zxv_string("function"))) {
    if (!has_stop) {
      py_throw("ValueError", "cannot materialize unbounded islice");
    }
    for (size_t idx = 0; idx < stop; idx++) {
      zx_value step_res = zxv_method0(src, "next");
      if (zxv_truth(zxv_get(step_res, zxv_string("done")))) {
        break;
      }
      if (idx >= start && (idx - start) % step == 0) {
        zxv_set(out, zxv_number((double)oidx++),
                zxv_get(step_res, zxv_string("value")));
      }
    }
    return out;
  }
  zx_value arr = py_to_array(src);
  size_t len = (size_t)zxv_length(arr);
  size_t limit = (!has_stop || stop > len) ? len : stop;
  for (size_t idx = start; idx < limit; idx += step) {
    zxv_set(out, zxv_number((double)oidx++), zxv_get(arr, zxv_number((double)idx)));
  }
  return out;
}

static zx_value it_chain(zx_value ctx, zx_value args) {
  (void)ctx;
  zx_value out = zxv_array();
  size_t n = (size_t)zxv_length(args), oidx = 0;
  for (size_t i = 0; i < n; i++) {
    zx_value arr = py_to_array(zxv_get(args, zxv_number((double)i)));
    size_t len = (size_t)zxv_length(arr);
    for (size_t j = 0; j < len; j++) {
      zxv_set(out, zxv_number((double)oidx++), zxv_get(arr, zxv_number((double)j)));
    }
  }
  return out;
}

static zx_value it_chain_from_iterable(zx_value ctx, zx_value args) {
  return it_chain(ctx, py_to_array(zxv_get(args, zxv_number(0))));
}

static zx_value it_accumulate(zx_value ctx, zx_value args) {
  (void)ctx;
  zx_value kw;
  size_t n = py_split_args(args, &kw);
  zx_value arr = py_to_array(py_require_arg(args, n, 0, kw, "iterable"));
  zx_value fn = py_arg(args, n, 1, kw, "func", zxv_null());
  zx_value init = py_arg(args, n, 2, kw, "initial", zxv_undefined());
  size_t len = (size_t)zxv_length(arr);
  zx_value out = zxv_array();
  size_t oidx = 0, start = 0;
  zx_value total = zxv_undefined();
  if (!zxv_equal(init, zxv_undefined())) {
    total = init;
    zxv_set(out, zxv_number((double)oidx++), total);
  } else if (len > 0) {
    total = zxv_get(arr, zxv_number(0));
    zxv_set(out, zxv_number((double)oidx++), total);
    start = 1;
  }
  for (size_t i = start; i < len; i++) {
    zx_value cur = zxv_get(arr, zxv_number((double)i));
    total = py_absent(fn) ? zxv_number(zxv_as_number(total) + zxv_as_number(cur))
                          : zxv_call2(fn, total, cur);
    zxv_set(out, zxv_number((double)oidx++), total);
  }
  return out;
}

static zx_value it_compress(zx_value ctx, zx_value args) {
  (void)ctx;
  zx_value data = py_to_array(zxv_get(args, zxv_number(0)));
  zx_value sels = py_to_array(zxv_get(args, zxv_number(1)));
  size_t ld = (size_t)zxv_length(data), ls = (size_t)zxv_length(sels);
  size_t lim = ld < ls ? ld : ls, oidx = 0;
  zx_value out = zxv_array();
  for (size_t i = 0; i < lim; i++) {
    if (zxv_truth(zxv_get(sels, zxv_number((double)i)))) {
      zxv_set(out, zxv_number((double)oidx++), zxv_get(data, zxv_number((double)i)));
    }
  }
  return out;
}

static zx_value it_dropwhile(zx_value ctx, zx_value args) {
  (void)ctx;
  zx_value pred = zxv_get(args, zxv_number(0));
  zx_value arr = py_to_array(zxv_get(args, zxv_number(1)));
  size_t len = (size_t)zxv_length(arr), oidx = 0;
  zx_value out = zxv_array();
  int dropping = 1;
  for (size_t i = 0; i < len; i++) {
    zx_value v = zxv_get(arr, zxv_number((double)i));
    if (dropping && zxv_truth(zxv_call1(pred, v))) {
      continue;
    }
    dropping = 0;
    zxv_set(out, zxv_number((double)oidx++), v);
  }
  return out;
}

static zx_value it_takewhile(zx_value ctx, zx_value args) {
  (void)ctx;
  zx_value pred = zxv_get(args, zxv_number(0));
  zx_value arr = py_to_array(zxv_get(args, zxv_number(1)));
  size_t len = (size_t)zxv_length(arr), oidx = 0;
  zx_value out = zxv_array();
  for (size_t i = 0; i < len; i++) {
    zx_value v = zxv_get(arr, zxv_number((double)i));
    if (!zxv_truth(zxv_call1(pred, v))) {
      break;
    }
    zxv_set(out, zxv_number((double)oidx++), v);
  }
  return out;
}

static zx_value it_filterfalse(zx_value ctx, zx_value args) {
  (void)ctx;
  zx_value pred = zxv_get(args, zxv_number(0));
  zx_value arr = py_to_array(zxv_get(args, zxv_number(1)));
  size_t len = (size_t)zxv_length(arr), oidx = 0;
  zx_value out = zxv_array();
  for (size_t i = 0; i < len; i++) {
    zx_value v = zxv_get(arr, zxv_number((double)i));
    int keep = py_absent(pred) ? !zxv_truth(v) : !zxv_truth(zxv_call1(pred, v));
    if (keep) {
      zxv_set(out, zxv_number((double)oidx++), v);
    }
  }
  return out;
}

static zx_value it_starmap(zx_value ctx, zx_value args) {
  (void)ctx;
  zx_value fn = zxv_get(args, zxv_number(0));
  zx_value arr = py_to_array(zxv_get(args, zxv_number(1)));
  size_t len = (size_t)zxv_length(arr);
  zx_value out = zxv_array();
  for (size_t i = 0; i < len; i++) {
    zx_value row = py_to_array(zxv_get(arr, zxv_number((double)i)));
    zxv_set(out, zxv_number((double)i), zxv_call(fn, row));
  }
  return out;
}

static zx_value it_zip_longest(zx_value ctx, zx_value args) {
  (void)ctx;
  zx_value kw;
  size_t n = py_split_args(args, &kw);
  zx_value fill = py_arg(args, n, n, kw, "fillvalue", zxv_null());
  zx_value lists = zxv_array();
  size_t max_len = 0;
  for (size_t i = 0; i < n; i++) {
    zx_value a = py_to_array(zxv_get(args, zxv_number((double)i)));
    size_t l = (size_t)zxv_length(a);
    if (l > max_len) {
      max_len = l;
    }
    zxv_set(lists, zxv_number((double)i), a);
  }
  zx_value out = zxv_array();
  for (size_t r = 0; r < max_len; r++) {
    zx_value tup = zxv_array();
    for (size_t c = 0; c < n; c++) {
      zx_value a = zxv_get(lists, zxv_number((double)c));
      zxv_set(tup, zxv_number((double)c),
              r < (size_t)zxv_length(a) ? zxv_get(a, zxv_number((double)r)) : fill);
    }
    zxv_set(out, zxv_number((double)r), py_tuple_from_array(tup));
  }
  return out;
}

static zx_value it_product(zx_value ctx, zx_value args) {
  (void)ctx;
  zx_value kw;
  size_t n = py_split_args(args, &kw);
  int repeat = (int)zxv_as_number(py_arg(args, n, n, kw, "repeat", zxv_number(1)));
  if (repeat < 0) {
    py_throw("ValueError", "repeat argument cannot be negative");
  }
  zx_value pools = zxv_array();
  size_t pidx = 0;
  for (int r = 0; r < repeat; r++) {
    for (size_t i = 0; i < n; i++) {
      zxv_set(pools, zxv_number((double)pidx++),
              py_to_array(zxv_get(args, zxv_number((double)i))));
    }
  }
  zx_value res = zxv_array();
  zxv_set(res, zxv_number(0), zxv_array());
  for (size_t p = 0; p < pidx; p++) {
    zx_value pool = zxv_get(pools, zxv_number((double)p));
    size_t plen = (size_t)zxv_length(pool), rlen = (size_t)zxv_length(res);
    zx_value next = zxv_array();
    size_t nidx = 0;
    for (size_t i = 0; i < rlen; i++) {
      zx_value prefix = zxv_get(res, zxv_number((double)i));
      size_t pre_len = (size_t)zxv_length(prefix);
      for (size_t j = 0; j < plen; j++) {
        zx_value row = zxv_array();
        for (size_t k = 0; k < pre_len; k++) {
          zxv_set(row, zxv_number((double)k), zxv_get(prefix, zxv_number((double)k)));
        }
        zxv_set(row, zxv_number((double)pre_len), zxv_get(pool, zxv_number((double)j)));
        zxv_set(next, zxv_number((double)nidx++), row);
      }
    }
    res = next;
  }
  size_t rlen = (size_t)zxv_length(res);
  for (size_t i = 0; i < rlen; i++) {
    py_tuple_from_array(zxv_get(res, zxv_number((double)i)));
  }
  return res;
}

static void perm_rec(zx_value pool, size_t n, size_t r, int *used, zx_value cur,
                     size_t depth, zx_value out) {
  if (depth == r) {
    zx_value copy = zxv_array();
    for (size_t i = 0; i < r; i++) {
      zxv_set(copy, zxv_number((double)i), zxv_get(cur, zxv_number((double)i)));
    }
    zxv_set(out, zxv_number(zxv_length(out)), py_tuple_from_array(copy));
    return;
  }
  for (size_t i = 0; i < n; i++) {
    if (used[i]) {
      continue;
    }
    used[i] = 1;
    zxv_set(cur, zxv_number((double)depth), zxv_get(pool, zxv_number((double)i)));
    perm_rec(pool, n, r, used, cur, depth + 1, out);
    used[i] = 0;
  }
}

static zx_value it_permutations(zx_value ctx, zx_value args) {
  (void)ctx;
  zx_value kw;
  size_t argc = py_split_args(args, &kw);
  zx_value pool = py_to_array(py_require_arg(args, argc, 0, kw, "iterable"));
  size_t n = (size_t)zxv_length(pool);
  zx_value rv = py_arg(args, argc, 1, kw, "r", zxv_null());
  size_t r = py_absent(rv) ? n : (size_t)zxv_as_number(rv);
  zx_value out = zxv_array();
  if (r > n) {
    return out;
  }
  int *used = (int *)calloc(n ? n : 1, sizeof(int));
  perm_rec(pool, n, r, used, zxv_array(), 0, out);
  free(used);
  return out;
}

static void comb_rec(zx_value pool, size_t n, size_t r, size_t start, int with_rep,
                     zx_value cur, size_t depth, zx_value out) {
  if (depth == r) {
    zx_value copy = zxv_array();
    for (size_t i = 0; i < r; i++) {
      zxv_set(copy, zxv_number((double)i), zxv_get(cur, zxv_number((double)i)));
    }
    zxv_set(out, zxv_number(zxv_length(out)), py_tuple_from_array(copy));
    return;
  }
  for (size_t i = start; i < n; i++) {
    zxv_set(cur, zxv_number((double)depth), zxv_get(pool, zxv_number((double)i)));
    comb_rec(pool, n, r, with_rep ? i : i + 1, with_rep, cur, depth + 1, out);
  }
}

static zx_value it_combinations_impl(zx_value args, int with_rep) {
  zx_value kw;
  size_t argc = py_split_args(args, &kw);
  zx_value pool = py_to_array(py_require_arg(args, argc, 0, kw, "iterable"));
  int r = (int)zxv_as_number(py_require_arg(args, argc, 1, kw, "r"));
  if (r < 0) {
    py_throw("ValueError", "r must be non-negative");
  }
  size_t n = (size_t)zxv_length(pool);
  zx_value out = zxv_array();
  if (!with_rep && (size_t)r > n) {
    return out;
  }
  if (n == 0 && r > 0) {
    return out;
  }
  comb_rec(pool, n, (size_t)r, 0, with_rep, zxv_array(), 0, out);
  return out;
}

static zx_value it_combinations(zx_value ctx, zx_value args) {
  (void)ctx;
  return it_combinations_impl(args, 0);
}

static zx_value it_combinations_wr(zx_value ctx, zx_value args) {
  (void)ctx;
  return it_combinations_impl(args, 1);
}

static zx_value it_pairwise(zx_value ctx, zx_value args) {
  (void)ctx;
  zx_value arr = py_to_array(zxv_get(args, zxv_number(0)));
  size_t len = (size_t)zxv_length(arr);
  zx_value out = zxv_array();
  for (size_t i = 0; i + 1 < len; i++) {
    zxv_set(out, zxv_number((double)i),
            py_tuple_from_array(zxv_list(zxv_get(arr, zxv_number((double)i)),
                                         zxv_get(arr, zxv_number((double)(i + 1))))));
  }
  return out;
}

static zx_value it_batched(zx_value ctx, zx_value args) {
  (void)ctx;
  zx_value arr = py_to_array(zxv_get(args, zxv_number(0)));
  int n = (int)zxv_as_number(zxv_get(args, zxv_number(1)));
  if (n < 1) {
    py_throw("ValueError", "n must be at least one");
  }
  size_t len = (size_t)zxv_length(arr), oidx = 0;
  zx_value out = zxv_array();
  for (size_t i = 0; i < len; i += (size_t)n) {
    zx_value batch = zxv_array();
    size_t bi = 0;
    for (size_t j = i; j < len && j < i + (size_t)n; j++) {
      zxv_set(batch, zxv_number((double)bi++), zxv_get(arr, zxv_number((double)j)));
    }
    zxv_set(out, zxv_number((double)oidx++), py_tuple_from_array(batch));
  }
  return out;
}

static zx_value it_groupby(zx_value ctx, zx_value args) {
  (void)ctx;
  zx_value kw;
  size_t n = py_split_args(args, &kw);
  zx_value arr = py_to_array(py_require_arg(args, n, 0, kw, "iterable"));
  zx_value key_fn = py_arg(args, n, 1, kw, "key", zxv_null());
  size_t len = (size_t)zxv_length(arr), oidx = 0;
  zx_value out = zxv_array();
  if (len == 0) {
    return out;
  }
  zx_value cur_key = zxv_undefined();
  zx_value cur_grp = zxv_undefined();
  for (size_t i = 0; i < len; i++) {
    zx_value item = zxv_get(arr, zxv_number((double)i));
    zx_value k = py_absent(key_fn) ? item : zxv_call1(key_fn, item);
    if (i == 0 || !zxv_equal(k, cur_key)) {
      cur_key = k;
      cur_grp = zxv_array();
      zxv_set(out, zxv_number((double)oidx++),
              py_tuple_from_array(zxv_list(cur_key, cur_grp)));
    }
    zxv_set(cur_grp, zxv_number(zxv_length(cur_grp)), item);
  }
  return out;
}

/* Each reader owns its position. Drop the consumed prefix as soon as the
 * slowest reader advances, so unbounded sources need only the lag in memory. */
static Value tee_next(Value reader, Value args) {
  (void)args;
  Value shared = zx_get(reader, "shared"), source = zx_get(shared, "source"),
        queue = zx_get(shared, "queue"), positions = zx_get(shared, "positions");
  int id = (int)zx_number(zx_get(reader, "id"));
  double first = zx_number(zx_get(shared, "base"));
  double pos = zx_number(zx_get(positions, id));
  if (pos >= first + zx_length(queue)) {
    Value item;
    if (zx_truth(zx_get(shared, "lazy"))) {
      Value next = zx_method(source, "next");
      if (zx_truth(zx_get(next, "done"))) {
        return next;
      }
      item = zx_get(next, "value");
    } else {
      if (pos >= zx_length(source)) {
        return zx_props("done", zx_bool(1));
      }
      item = zx_get(source, pos);
    }
    zx_method(queue, "push", item);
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
    zx_method(queue, "splice", 0, low - first);
    zx_set(shared, "base", low);
  }
  return zx_props("done", zx_bool(0), "value", value);
}

static Value it_tee(Value ctx, Value args) {
  (void)ctx;
  Value source = zx_get(args, 0), positions = zx_array(), out = zx_array();
  int n = zx_length(args) > 1 ? (int)zx_number(zx_get(args, 1)) : 2;
  if (n < 0) {
    py_throw("ValueError", "n must be >= 0");
  }
  int lazy = zx_equal(zxv_typeof(zx_get(source, "next")), "function");
  Value shared =
      zx_props("source", lazy ? source : py_to_array(source), "lazy", zx_bool(lazy),
               "queue", zx_array(), "positions", positions, "base", 0);
  for (int i = 0; i < n; i++) {
    zx_set(positions, i, 0);
    zx_set(out, i, make_lazy_iter(tee_next, zx_props("shared", shared, "id", i)));
  }
  return py_tuple_from_array(out);
}

static void zx_module_init(void) {
  zxv_export("tee", zxv_bind(it_tee, zx_undefined()),
             "(iterable: any, n?: number) => any[]");
  zx_value chain_fn = zxv_bind(it_chain, zxv_undefined());
  zxv_set(chain_fn, zxv_string("from_iterable"),
          zxv_bind(it_chain_from_iterable, zxv_undefined()));
  zxv_export("chain", chain_fn, "any");
  zxv_export("count", zxv_bind(it_count, zxv_undefined()),
             "(start?: number, step?: number) => any");
  zxv_export("cycle", zxv_bind(it_cycle, zxv_undefined()), "(iterable: any) => any");
  zxv_export("repeat", zxv_bind(it_repeat, zxv_undefined()),
             "(object: any, times?: number) => any");
  zxv_export("islice", zxv_bind(it_islice, zxv_undefined()),
             "(...args: any[]) => any[]");
  zxv_export("accumulate", zxv_bind(it_accumulate, zxv_undefined()),
             "(iterable: any, func?: any, initial?: any) => any[]");
  zxv_export("compress", zxv_bind(it_compress, zxv_undefined()),
             "(data: any, selectors: any) => any[]");
  zxv_export("dropwhile", zxv_bind(it_dropwhile, zxv_undefined()),
             "(predicate: any, iterable: any) => any[]");
  zxv_export("takewhile", zxv_bind(it_takewhile, zxv_undefined()),
             "(predicate: any, iterable: any) => any[]");
  zxv_export("filterfalse", zxv_bind(it_filterfalse, zxv_undefined()),
             "(predicate: any, iterable: any) => any[]");
  zxv_export("starmap", zxv_bind(it_starmap, zxv_undefined()),
             "(func: any, iterable: any) => any[]");
  zxv_export("zip_longest", zxv_bind(it_zip_longest, zxv_undefined()),
             "(...args: any[]) => any[]");
  zxv_export("product", zxv_bind(it_product, zxv_undefined()),
             "(...args: any[]) => any[]");
  zxv_export("permutations", zxv_bind(it_permutations, zxv_undefined()),
             "(iterable: any, r?: number) => any[]");
  zxv_export("combinations", zxv_bind(it_combinations, zxv_undefined()),
             "(iterable: any, r: number) => any[]");
  zxv_export("combinations_with_replacement",
             zxv_bind(it_combinations_wr, zxv_undefined()),
             "(iterable: any, r: number) => any[]");
  zxv_export("pairwise", zxv_bind(it_pairwise, zxv_undefined()),
             "(iterable: any) => any[]");
  zxv_export("batched", zxv_bind(it_batched, zxv_undefined()),
             "(iterable: any, n: number) => any[]");
  zxv_export("groupby", zxv_bind(it_groupby, zxv_undefined()),
             "(iterable: any, key?: any) => any[]");
}
