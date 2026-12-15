#include "py_common.h"

static zx_value partial_invoke(zx_value state, zx_value args) {
  zx_value fn = zxv_get(state, zxv_string("fn"));
  zx_value fixed = zxv_get(state, zxv_string("args"));
  zx_value fixed_kw = zxv_get(state, zxv_string("kw"));
  zx_value call_kw;
  size_t cn = py_split_args(args, &call_kw);
  zx_value combined = zxv_array();
  size_t flen = (size_t)zxv_length(fixed), idx = 0;
  for (size_t i = 0; i < flen; i++) {
    zxv_set(combined, zxv_number((double)idx++), zxv_get(fixed, zxv_number((double)i)));
  }
  for (size_t i = 0; i < cn; i++) {
    zxv_set(combined, zxv_number((double)idx++), zxv_get(args, zxv_number((double)i)));
  }
  if (!py_absent(fixed_kw) || !py_absent(call_kw)) {
    zx_value merged = zxv_object();
    if (!py_absent(fixed_kw)) {
      zx_value fk = zxv_keys(fixed_kw);
      for (size_t i = 0; i < (size_t)zxv_length(fk); i++) {
        zx_value k = zxv_get(fk, zxv_number((double)i));
        zxv_set(merged, k, zxv_get(fixed_kw, k));
      }
    }
    if (!py_absent(call_kw)) {
      zx_value ck = zxv_keys(call_kw);
      for (size_t i = 0; i < (size_t)zxv_length(ck); i++) {
        zx_value k = zxv_get(ck, zxv_number((double)i));
        zxv_set(merged, k, zxv_get(call_kw, k));
      }
    }
    zxv_set(combined, zxv_number((double)idx), zxv_record("$keywords", merged));
  }
  return zxv_call(fn, combined);
}

static zx_value fn_partial(zx_value ctx, zx_value args) {
  (void)ctx;
  zx_value kw;
  size_t n = py_split_args(args, &kw);
  if (n < 1) {
    py_throw("TypeError", "partial() missing required argument: func");
  }
  zx_value fn = zxv_get(args, zxv_number(0));
  zx_value fixed = zxv_array();
  for (size_t i = 1; i < n; i++) {
    zxv_set(fixed, zxv_number((double)(i - 1)), zxv_get(args, zxv_number((double)i)));
  }
  return zxv_bind(partial_invoke, zxv_record("fn", fn, "args", fixed, "kw", kw));
}

static zx_value fn_reduce(zx_value ctx, zx_value args) {
  (void)ctx;
  zx_value kw;
  size_t n = py_split_args(args, &kw);
  zx_value func = py_require_arg(args, n, 0, kw, "function");
  zx_value arr = py_to_array(py_require_arg(args, n, 1, kw, "sequence"));
  size_t len = (size_t)zxv_length(arr), start = 0;
  zx_value acc;
  zx_value init_v = py_arg(args, n, 2, kw, "initial", zxv_undefined());
  if (!zxv_equal(init_v, zxv_undefined())) {
    acc = init_v;
  } else {
    if (len == 0) {
      py_throw("TypeError", "reduce() of empty iterable with no initial value");
    }
    acc = zxv_get(arr, zxv_number(0));
    start = 1;
  }
  for (size_t i = start; i < len; i++) {
    acc = zxv_call2(func, acc, zxv_get(arr, zxv_number((double)i)));
  }
  return acc;
}

static zx_value lru_call(zx_value state, zx_value args) {
  zx_value fn = zxv_get(state, zxv_string("fn"));
  int maxsize = (int)zxv_as_number(zxv_get(state, zxv_string("maxsize")));
  zx_value keys = zxv_get(state, zxv_string("keys"));
  zx_value vals = zxv_get(state, zxv_string("vals"));
  size_t klen = (size_t)zxv_length(keys);
  size_t alen = (size_t)zxv_length(args);
  for (size_t i = 0; i < klen; i++) {
    zx_value entry = zxv_get(keys, zxv_number((double)i));
    if ((size_t)zxv_length(entry) != alen) {
      continue;
    }
    int match = 1;
    for (size_t j = 0; j < alen; j++) {
      if (!zxv_equal(zxv_get(entry, zxv_number((double)j)),
                     zxv_get(args, zxv_number((double)j)))) {
        match = 0;
        break;
      }
    }
    if (match) {
      zxv_set(state, zxv_string("hits"),
              zxv_number(zxv_as_number(zxv_get(state, zxv_string("hits"))) + 1));
      zx_value val = zxv_get(vals, zxv_number((double)i));
      /* Move hit to MRU end. */
      zxv_method2(keys, "splice", zxv_number((double)i), zxv_number(1));
      zxv_method2(vals, "splice", zxv_number((double)i), zxv_number(1));
      zxv_method1(keys, "push", entry);
      zxv_method1(vals, "push", val);
      return val;
    }
  }
  zxv_set(state, zxv_string("misses"),
          zxv_number(zxv_as_number(zxv_get(state, zxv_string("misses"))) + 1));
  zx_value res = zxv_call(fn, args);
  if (maxsize != 0) {
    if (maxsize > 0 && (int)zxv_length(keys) >= maxsize) {
      zxv_method0(keys, "shift");
      zxv_method0(vals, "shift");
    }
    zxv_method1(keys, "push", args);
    zxv_method1(vals, "push", res);
  }
  return res;
}

static zx_value lru_decorate(zx_value max_v, zx_value args) {
  zx_value fn = zxv_get(args, zxv_number(0));
  zx_value st = zxv_record("fn", fn, "maxsize", max_v, "keys", zxv_array(), "vals",
                           zxv_array(), "hits", zxv_number(0), "misses", zxv_number(0));
  return zxv_bind(lru_call, st);
}

static zx_value fn_lru_cache(zx_value ctx, zx_value args) {
  (void)ctx;
  zx_value kw;
  size_t n = py_split_args(args, &kw);
  if (n == 1 &&
      zxv_equal(zxv_typeof(zxv_get(args, zxv_number(0))), zxv_string("function"))) {
    return lru_decorate(zxv_number(128), args);
  }
  zx_value max_v = py_arg(args, n, 0, kw, "maxsize", zxv_number(128));
  if (py_absent(max_v)) {
    max_v = zxv_number(-1);
  }
  return zxv_bind(lru_decorate, max_v);
}

static zx_value fn_cache(zx_value ctx, zx_value args) {
  (void)ctx;
  return lru_decorate(zxv_number(-1), args);
}

static zx_value cmp_key_lt(zx_value self, zx_value args) {
  zx_value other = zxv_get(args, zxv_number(0));
  return zxv_boolean(zxv_as_number(zxv_call2(zxv_get(self, zxv_string("_cmp")),
                                             zxv_get(self, zxv_string("obj")),
                                             zxv_get(other, zxv_string("obj")))) < 0);
}

static zx_value cmp_key_wrap(zx_value cmp_fn, zx_value args) {
  zx_value obj = zxv_get(args, zxv_number(0));
  zx_value k = zxv_record("obj", obj, "_cmp", cmp_fn);
  zxv_set(k, zxv_string("__lt__"), zxv_bind(cmp_key_lt, k));
  return k;
}

static zx_value fn_cmp_to_key(zx_value ctx, zx_value args) {
  (void)ctx;
  return zxv_bind(cmp_key_wrap, zxv_get(args, zxv_number(0)));
}

static void zx_module_init(void) {
  zxv_export("partial", zxv_bind(fn_partial, zxv_undefined()),
             "(func: any, ...args: any[]) => any");
  zxv_export("reduce", zxv_bind(fn_reduce, zxv_undefined()),
             "(func: any, iterable: any, initial?: any) => any");
  zxv_export("lru_cache", zxv_bind(fn_lru_cache, zxv_undefined()),
             "(maxsize?: any) => any");
  zxv_export("cache", zxv_bind(fn_cache, zxv_undefined()),
             "(user_function: any) => any");
  zxv_export("cmp_to_key", zxv_bind(fn_cmp_to_key, zxv_undefined()),
             "(mycmp: any) => any");
}
