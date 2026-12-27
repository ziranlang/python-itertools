#include "../python/py_index.h"
#include "../python/py_text.h"
#include <zx.h>
static Value cache_clear(Value st, Value args);
static Value cache_info(Value st, Value args);

static void copy_keywords(Value target, Value source) {
  if (py_absent(source)) {
    return;
  }
  Value keys = zxv_keys(source);
  for (int i = 0; i < zx_length(keys); i++) {
    Value key = zx_get(keys, i);
    zx_set(target, key, zx_get(source, key));
  }
}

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
  if (zx_length(zxv_keys(fixed_kw)) || !py_absent(call_kw)) {
    Value merged = zx_object();
    copy_keywords(merged, fixed_kw);
    copy_keywords(merged, call_kw);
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
  // Keep a private copy of the caller's keywords. Mutating partial.keywords
  // changes subsequent calls, but a call-time override never changes it.
  Value keywords = zx_object();
  copy_keywords(keywords, kw);
  py_tuple_from_array(fixed);
  Value result =
      zxv_bind(partial_invoke, zxv_record("fn", fn, "args", fixed, "kw", keywords));
  zx_set(result, "func", fn);
  zx_set(result, "args", fixed);
  zx_set(result, "keywords", keywords);
  return result;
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

/* The arguments of a call as one key. Keyword arguments follow a marker. */
static Value fn_update_wrapper(Value ctx, Value args);

static Value cache_type(Value value) {
  if (py_is_float(value)) {
    return zx("float");
  }
  Value type = py_absent(value) ? zx_undefined() : zx_get(value, "$type");
  return py_absent(type) ? py_type_name(value) : type;
}

/* CPython uses an exact int or string directly for untyped unary calls.
 * In composite keys the positional count separates keywords without a
 * sentinel that could collide with a caller's own argument. Preserve the
 * keyword order and, for typed caches, the immediate argument types. */
static Value call_key(Value args, int typed) {
  Value keywords;
  size_t count = py_split_args(args, &keywords);
  Value names = py_absent(keywords) ? zx_array() : zxv_keys(keywords);
  if (!typed && count == 1 && !zx_length(names)) {
    Value first = zx_get(args, 0);
    if (zxv_is_string(first) || (zxv_is_number(first) && !py_is_float(first)) ||
        py_is_bigint(first)) {
      return first;
    }
  }
  Value key = zx_list(count);
  for (size_t i = 0; i < count; i++) {
    zxv_append(key, zx_get(args, i));
  }
  for (int i = 0; i < zx_length(names); i++) {
    Value name = zx_get(names, i);
    zxv_append(key, name);
    zxv_append(key, zx_get(keywords, name));
  }
  if (typed) {
    for (size_t i = 0; i < count; i++) {
      zxv_append(key, cache_type(zx_get(args, i)));
    }
    for (int i = 0; i < zx_length(names); i++) {
      zxv_append(key, cache_type(zx_get(keywords, zx_get(names, i))));
    }
  }
  return py_tuple_from_array(key);
}

static zx_value lru_call(zx_value state, zx_value args) {
  zx_value fn = zxv_get(state, zxv_string("fn"));
  double maxsize = zxv_as_number(zxv_get(state, zxv_string("maxsize")));
  if (!maxsize) {
    zx_set(state, "misses", zx_number(zx_get(state, "misses")) + 1);
    return zxv_call(fn, args);
  }
  zx_value key = call_key(args, zx_truth(zx_get(state, "typed")));
  int at = py_store_find(state, key);
  if (at >= 0) {
    zxv_set(state, zxv_string("hits"),
            zxv_number(zxv_as_number(zxv_get(state, zxv_string("hits"))) + 1));
    zx_value val = zx_get(zx_get(state, "_vals"), at);
    /* Without a limit the order of use doesn't matter. */
    if (maxsize > 0) {
      key = zx_get(zx_get(state, "_keys"), at);
      py_store_remove(state, at);
      py_store_add(state, key, val, 0);
    }
    return val;
  }
  zxv_set(state, zxv_string("misses"),
          zxv_number(zxv_as_number(zxv_get(state, zxv_string("misses"))) + 1));
  zx_value res = zxv_call(fn, args);
  /* The function may have called itself with the same arguments. */
  if (py_store_find(state, key) < 0) {
    if (maxsize > 0 && (int)zx_length(zx_get(state, "_keys")) >= maxsize) {
      py_store_remove(state, 0);
    }
    py_store_add(state, key, res, 0);
  }
  return res;
}

static Value cache_parameters(Value state, Value args) {
  (void)args;
  Value max = zx_get(state, "maxsize");
  return zxv_new_map(zx_list(zx_list("maxsize", zx_number(max) < 0 ? zx_null() : max),
                             zx_list("typed", zx_get(state, "typed"))));
}

static Value lru_decorate(Value options, Value args) {
  Value fn = zx_get(args, 0);
  if (!zx_equal(zxv_typeof(fn), "function")) {
    py_throw("TypeError", "the first argument must be callable");
  }
  Value st =
      zx_props("fn", fn, "maxsize", zx_get(options, 0), "typed", zx_get(options, 1),
               "_keys", zx_array(), "_vals", zx_array(), "hits", 0, "misses", 0);
  Value wrapped = zxv_bind(lru_call, st);
  zx_set(wrapped, "cache_info", zxv_bind(cache_info, st));
  zx_set(wrapped, "cache_clear", zxv_bind(cache_clear, st));
  zx_set(wrapped, "cache_parameters", zxv_bind(cache_parameters, st));
  return fn_update_wrapper(zx_null(), zx_list(wrapped, fn));
}

static Value fn_lru_cache(Value ctx, Value args) {
  (void)ctx;
  Value kw;
  size_t n = py_split_args(args, &kw);
  const char *names[] = {"maxsize", "typed"};
  py_validate_keywords(kw, n, names, 2);
  if (n > 2) {
    py_throw_val("TypeError",
                 zx_join("lru_cache() takes from 0 to 2 positional arguments but ",
                         py_digits(n), " were given"));
  }
  Value max = py_arg(args, n, 0, kw, "maxsize", zx(128));
  Value typed = py_arg(args, n, 1, kw, "typed", zx_bool(0));
  if (zx_equal(zxv_typeof(max), "function") && zx_equal(zxv_typeof(typed), "boolean")) {
    return lru_decorate(zx_list(128, typed), zx_list(max));
  }
  if (py_absent(max)) {
    max = zx(-1);
  } else if (!py_is_real(max) || py_is_float(max)) {
    py_throw("TypeError",
             "Expected first argument to be an integer, a callable, or None");
  } else if (zx_number(max) < 0) {
    max = zx(0);
  }
  return zxv_bind(lru_decorate, zx_list(max, typed));
}

static Value fn_cache(Value ctx, Value args) {
  (void)ctx;
  Value kw;
  size_t n = py_split_args(args, &kw);
  const char *names[] = {"user_function"};
  py_validate_keywords(kw, n, names, 1);
  if (n > 1) {
    py_throw_val("TypeError", zx_join("cache() takes 1 positional argument but ",
                                      py_digits(n), " were given"));
  }
  Value fn = py_require_arg(args, n, 0, kw, "user_function");
  return lru_decorate(zx_list(-1, zx_bool(0)), zx_list(fn));
}

static double cmp_key_order(zx_value self, zx_value args) {
  zx_value other = zxv_get(args, zxv_number(0));
  return zxv_as_number(zxv_call2(zxv_get(self, zxv_string("_cmp")),
                                 zxv_get(self, zxv_string("obj")),
                                 zxv_get(other, zxv_string("obj"))));
}

static zx_value cmp_key_lt(zx_value self, zx_value args) {
  return zxv_boolean(cmp_key_order(self, args) < 0);
}

static zx_value cmp_key_le(zx_value self, zx_value args) {
  return zxv_boolean(cmp_key_order(self, args) <= 0);
}

static zx_value cmp_key_gt(zx_value self, zx_value args) {
  return zxv_boolean(cmp_key_order(self, args) > 0);
}

static zx_value cmp_key_ge(zx_value self, zx_value args) {
  return zxv_boolean(cmp_key_order(self, args) >= 0);
}

static zx_value cmp_key_eq(zx_value self, zx_value args) {
  return zxv_boolean(cmp_key_order(self, args) == 0);
}

static zx_value cmp_key_wrap(zx_value cmp_fn, zx_value args) {
  zx_value obj = zxv_get(args, zxv_number(0));
  zx_value k = zxv_record("obj", obj, "_cmp", cmp_fn);
  zxv_set(k, zxv_string("__lt__"), zxv_bind(cmp_key_lt, k));
  zxv_set(k, zxv_string("__le__"), zxv_bind(cmp_key_le, k));
  zxv_set(k, zxv_string("__gt__"), zxv_bind(cmp_key_gt, k));
  zxv_set(k, zxv_string("__ge__"), zxv_bind(cmp_key_ge, k));
  zxv_set(k, zxv_string("__eq__"), zxv_bind(cmp_key_eq, k));
  return k;
}

static zx_value fn_cmp_to_key(zx_value ctx, zx_value args) {
  (void)ctx;
  return zxv_bind(cmp_key_wrap, zxv_get(args, zxv_number(0)));
}

static Value cache_info(Value st, Value args) {
  (void)args;
  Value max = zx_get(st, "maxsize");
  Value info = py_tuple_from_array(zx_list(zx_get(st, "hits"), zx_get(st, "misses"),
                                           zx_number(max) < 0 ? zx_null() : max,
                                           zx_length(zx_get(st, "_keys"))));
  zx_set(info, "hits", zx_get(info, 0));
  zx_set(info, "misses", zx_get(info, 1));
  zx_set(info, "maxsize", zx_get(info, 2));
  zx_set(info, "currsize", zx_get(info, 3));
  return info;
}

static Value cache_clear(Value st, Value args) {
  (void)args;
  py_store_reset(st, zx_array(), zx_array());
  zx_set(st, "hits", 0);
  zx_set(st, "misses", 0);
  return zx_null();
}

static Value wrapper_assignments(void) {
  return py_tuple_from_array(zx_list("__module__", "__name__", "__qualname__",
                                     "__doc__", "__annotations__", "__type_params__"));
}

static Value wrapper_updates(void) {
  return py_tuple_from_array(zx_list("__dict__"));
}

static Value fn_update_wrapper(Value ctx, Value args) {
  (void)ctx;
  Value kw;
  size_t n = py_split_args(args, &kw);
  Value dst = py_require_arg(args, n, 0, kw, "wrapper"),
        src = py_require_arg(args, n, 1, kw, "wrapped");
  Value assigned =
      py_to_array(py_arg(args, n, 2, kw, "assigned", wrapper_assignments()));
  Value updated = py_to_array(py_arg(args, n, 3, kw, "updated", wrapper_updates()));
  for (int i = 0; i < zx_length(assigned); i++) {
    Value k = zx_get(assigned, i), v = zxv_get(src, k);
    if (!zx_equal(v, zx_undefined())) {
      zxv_set(dst, k, v);
    }
  }
  for (int i = 0; i < zx_length(updated); i++) {
    Value name = zx_get(updated, i), from = zxv_get(src, name), to = zxv_get(dst, name);
    /* In ZX, a function's own properties hold its Python instance dictionary. */
    if (zx_equal(name, "__dict__")) {
      if (py_absent(from)) {
        from = src;
      }
      if (py_absent(to)) {
        to = dst;
      }
    }
    if (py_absent(to)) {
      py_throw_val("AttributeError", name);
    }
    if (py_absent(from)) {
      continue;
    }
    Value keys = zxv_keys(from);
    for (int j = 0; j < zx_length(keys); j++) {
      Value key = zx_get(keys, j);
      if (zx_equal(from, src) && zxv_index(wrapper_assignments(), key, 0) >= 0) {
        continue;
      }
      zxv_set(to, key, zxv_get(from, key));
    }
  }
  zx_set(dst, "__wrapped__", src);
  return dst;
}

static Value apply_wraps(Value options, Value args) {
  return fn_update_wrapper(zx_null(), zx_list(zx_get(args, 0), zx_get(options, 0),
                                              zx_get(options, 1), zx_get(options, 2)));
}

static Value fn_wraps(Value ctx, Value args) {
  (void)ctx;
  Value kw;
  size_t n = py_split_args(args, &kw);
  return zxv_bind(apply_wraps,
                  zx_list(py_require_arg(args, n, 0, kw, "wrapped"),
                          py_arg(args, n, 1, kw, "assigned", wrapper_assignments()),
                          py_arg(args, n, 2, kw, "updated", wrapper_updates())));
}

static Value bind_partialmethod(Value spec, Value args) {
  Value instance = zx_get(args, 0), fn = zx_get(spec, 0);
  Value fixed = zxv_range(spec, 1, zx_length(spec) - 1);
  if (!py_absent(instance)) {
    py_list_insert(fixed, 0, instance);
  }
  py_list_insert(fixed, 0, fn);
  return fn_partial(zx_null(), fixed);
}

static Value fn_partialmethod(Value ctx, Value args) {
  (void)ctx;
  if (!zx_equal(zxv_typeof(zx_get(args, 0)), "function")) {
    py_throw("TypeError", "partialmethod requires a callable");
  }
  return zx_props("func", zx_get(args, 0), "__get__",
                  zxv_bind(bind_partialmethod, args));
}

static Value set_cached_name(Value self, Value args) {
  Value old = zx_get(self, "attrname"), name = zx_get(args, 1);
  if (!py_absent(old) && !zx_equal(old, name)) {
    py_throw("TypeError",
             "Cannot assign the same cached_property to two different names");
  }
  zx_set(self, "attrname", name);
  return zx_null();
}

static Value get_cached(Value self, Value args) {
  Value instance = zx_get(args, 0), name = zx_get(self, "attrname");
  if (py_absent(instance)) {
    return self;
  }
  if (py_absent(name)) {
    py_throw("TypeError",
             "Cannot use cached_property instance without calling __set_name__ on it");
  }
  /* A class of Python reads this again only while the instance has no value. */
  Value result = zxv_index(zxv_keys(instance), name, 0) < 0 ? zx_undefined()
                                                            : zxv_get(instance, name);
  if (zx_equal(result, zx_undefined())) {
    result = zx_call(zx_get(self, "func"), instance);
    zxv_set(instance, name, result);
  }
  return result;
}

static Value fn_cached_property(Value ctx, Value args) {
  (void)ctx;
  Value d = zx_props("func", zx_get(args, 0), "attrname", zx_null());
  zx_set(d, "__get__", zxv_bind(get_cached, d));
  zx_set(d, "__set_name__", zxv_bind(set_cached_name, d));
  return d;
}

/* Keep user-defined types as identities. Primitive values in the portable ABI
 * use the corresponding Python type name as their dispatch key. */
static Value type_key(Value cls) {
  Value name = zx_get(cls, "__name__");
  if (zx_equal(name, "int") || zx_equal(name, "bool") || zx_equal(name, "str") ||
      zx_equal(name, "float") || zx_equal(name, "list") || zx_equal(name, "tuple") ||
      zx_equal(name, "object") || zx_equal(name, "NoneType")) {
    return name;
  }
  return cls;
}

static Value value_type(Value v) {
  if (py_absent(v)) {
    return zx("NoneType");
  }
  if (zxv_is_number(v)) {
    return zx(floor(zx_number(v)) == zx_number(v) ? "int" : "float");
  }
  if (zxv_is_string(v)) {
    return zx("str");
  }
  if (zx_equal(zxv_typeof(v), "boolean")) {
    return zx("bool");
  }
  if (zxv_is_array(v)) {
    return zx(zx_truth(zx_get(v, "$tuple")) ? "tuple" : "list");
  }
  return zx_get(v, "$type");
}

static Value choose_dispatch(Value registry, Value args) {
  Value cls = type_key(zx_get(args, 0));
  while (!py_absent(cls)) {
    for (int i = (int)zx_length(registry) - 1; i >= 0; i--) {
      Value pair = zx_get(registry, i);
      if (zx_equal(zx_get(pair, 0), cls)) {
        return zx_get(pair, 1);
      }
    }
    cls = zx_equal(cls, "bool") ? zx("int") : zx_get(cls, "__base__");
  }
  return zx_get(zx_get(registry, 0), 1);
}

static Value register_handler(Value state, Value args) {
  Value registry = zx_get(state, 0), cls = zx_get(state, 1);
  if (py_absent(cls)) {
    cls = type_key(zx_get(args, 0));
    if (zx_length(args) < 2) {
      return zxv_bind(register_handler, zx_list(registry, cls));
    }
  }
  Value fn = zx_get(args, zx_length(args) - 1);
  if (!zx_equal(zxv_typeof(fn), "function")) {
    py_throw("TypeError", "registered implementation must be callable");
  }
  for (int i = 0; i < zx_length(registry); i++) {
    Value entry = zx_get(registry, i);
    if (zx_equal(zx_get(entry, 0), cls)) {
      zx_set(entry, 1, fn);
      return fn;
    }
  }
  zxv_append(registry, zx_list(cls, fn));
  return fn;
}

static Value call_dispatch(Value state, Value args) {
  if (!zx_length(args)) {
    py_throw("TypeError", "dispatch requires a positional argument");
  }
  Value fn = choose_dispatch(zx_get(state, 0), zx_list(value_type(zx_get(args, 0))));
  Value instance = zx_get(state, 1);
  if (!py_absent(instance)) {
    args = py_list_concat(zx_list(instance), args);
  }
  return zxv_call(fn, args);
}

static Value bind_dispatch(Value d, Value args) {
  Value bound =
      zxv_bind(call_dispatch, zx_list(zx_get(d, "_registry"), zx_get(args, 0)));
  zx_set(bound, "register", zx_get(d, "register"));
  return bound;
}

static Value fn_dispatch(Value method, Value args) {
  Value def = zx_get(args, 0), registry = zx_list(zx_list("object", def));
  Value d = zx_truth(method) ? zx_object()
                             : zxv_bind(call_dispatch, zx_list(registry, zx_null()));
  zx_set(d, "_registry", registry);
  zx_set(d, "register", zxv_bind(register_handler, zx_list(registry, zx_null())));
  zx_set(d, "dispatch", zxv_bind(choose_dispatch, registry));
  zx_set(d, "__wrapped__", def);
  if (zx_truth(method)) {
    zx_set(d, "__get__", zxv_bind(bind_dispatch, d));
  }
  return d;
}

/* Derive each missing relation from the user-supplied root and equality. */
static Value compare_order(Value relation, Value args) {
  Value cls = zx_get(relation, 0), a = zx_get(args, 0), b = zx_get(args, 1);
  int source = (int)zx_number(zx_get(relation, 1)),
      target = (int)zx_number(zx_get(relation, 2));
  int result = zx_truth(zxv_call(zx_get(relation, 3), args));
  if ((source < 2) != (target < 2)) {
    result = !result;
  }
  if (((source ^ target) & 1) != ((source < 2) != (target < 2))) {
    Value eq = zx_get(cls, "__eq__");
    int same = py_absent(eq) ? zx_equal(a, b) : zx_truth(zx_call(eq, a, b));
    result = (target & 1) ? (result || same) : (result && !same);
  }
  return zx_bool(result);
}

static Value fn_total_ordering(Value ctx, Value args) {
  (void)ctx;
  const char *names[] = {"__lt__", "__le__", "__gt__", "__ge__"};
  Value cls = zx_get(args, 0);
  int source = 0;
  while (source < 4 && py_absent(zx_get(cls, names[source]))) {
    source++;
  }
  if (source == 4) {
    py_throw("ValueError", "must define at least one ordering operation");
  }
  Value root = zx_get(cls, names[source]);
  for (int i = 0; i < 4; i++) {
    if (py_absent(zx_get(cls, names[i]))) {
      zx_set(cls, names[i], zxv_bind(compare_order, zx_list(cls, source, i, root)));
    }
  }
  return cls;
}

static void zx_module_init(void) {
  zxv_export("WRAPPER_ASSIGNMENTS", wrapper_assignments());
  zxv_export("WRAPPER_UPDATES", wrapper_updates());
  zxv_export("wraps", zxv_bind(fn_wraps, zx_null()));
  zxv_export("update_wrapper", zxv_bind(fn_update_wrapper, zx_null()));
  zxv_export("partialmethod", zxv_bind(fn_partialmethod, zx_null()));
  zxv_export("cached_property", zxv_bind(fn_cached_property, zx_null()));
  zxv_export("singledispatch", zxv_bind(fn_dispatch, zx_bool(0)));
  zxv_export("singledispatchmethod", zxv_bind(fn_dispatch, zx_bool(1)));
  zxv_export("total_ordering", zxv_bind(fn_total_ordering, zx_null()));
  zxv_export("partial", zxv_bind(fn_partial, zxv_undefined()));
  zxv_export("reduce", zxv_bind(fn_reduce, zxv_undefined()));
  zxv_export("lru_cache", zxv_bind(fn_lru_cache, zxv_undefined()));
  zxv_export("cache", zxv_bind(fn_cache, zxv_undefined()));
  zxv_export("cmp_to_key", zxv_bind(fn_cmp_to_key, zxv_undefined()));
}
