#include "../python/py_common.h"
#include <zx.h>

enum Operation {
  PLUS,
  MINUS,
  PRODUCT,
  DIVIDE,
  FLOOR_DIVIDE,
  REMAINDER,
  POWER,
  LESS,
  NEGATE,
  POSITIVE,
  ABSOLUTE
};

static Value arithmetic(Value mode, Value args) {
  int op = (int)zx_number(mode);
  if (zx_length(args) != (op >= NEGATE ? 1 : 2)) {
    py_throw("TypeError", "invalid operator argument count");
  }
  Value a = zx_get(args, 0), b = zx_get(args, 1);
  if (op == PLUS && zxv_is_string(a) && zxv_is_string(b)) {
    return zxv_concat(a, b);
  }
  if (op == PLUS && zxv_is_array(a) && zxv_is_array(b)) {
    int tuple = zx_truth(zx_get(a, "$tuple"));
    if (tuple != zx_truth(zx_get(b, "$tuple"))) {
      py_throw("TypeError", "incompatible sequences");
    }
    Value items = zxv_method1(a, "concat", b);
    return tuple ? py_tuple_from_array(items) : items;
  }
  if (!zxv_is_number(a) || (op < NEGATE && !zxv_is_number(b))) {
    py_throw("TypeError", "unsupported operand type");
  }
  double x = zx_number(a), y = op < NEGATE ? zx_number(b) : 0;
  if ((op == DIVIDE || op == FLOOR_DIVIDE || op == REMAINDER) && y == 0) {
    py_throw("ZeroDivisionError", "division by zero");
  }
  switch (op) {
  case PLUS:
    return zx(x + y);
  case MINUS:
    return zx(x - y);
  case PRODUCT:
    return zx(x * y);
  case DIVIDE:
    return zx(x / y);
  case FLOOR_DIVIDE:
    return zx(floor(x / y));
  case REMAINDER:
    return zx(x - y * floor(x / y));
  case POWER:
    if (x == 0 && y < 0) {
      py_throw("ZeroDivisionError", "zero cannot be raised to a negative power");
    }
    return zx(pow(x, y));
  case LESS:
    return zx_bool(x < y);
  case NEGATE:
    return zx(-x);
  case POSITIVE:
    return a;
  default:
    return zx(fabs(x));
  }
}

static Value item(Value obj, Value key) {
  if (py_is_map(obj)) {
    if (!zx_truth(zxv_method1(obj, "has", key))) {
      py_throw_val("KeyError", key);
    }
    return zxv_method1(obj, "get", key);
  }
  if (zxv_is_string(obj)) {
    obj = py_to_array(obj);
  }
  if (zxv_is_array(obj) || py_is_bytes(obj)) {
    double index = zx_number(key);
    if (!zxv_is_number(key) || index != floor(index)) {
      py_throw("TypeError", "index must be an integer");
    }
    if (index < 0) {
      index += zx_length(obj);
    }
    if (index < 0 || index >= zx_length(obj)) {
      py_throw("IndexError", "index out of range");
    }
    return zx_get(obj, index);
  }
  if (!py_absent(obj) && !py_absent(zx_get(obj, "__getitem__"))) {
    return zxv_method1(obj, "__getitem__", key);
  }
  py_throw("TypeError", "object is not subscriptable");
}

static Value getitem(Value keys, Value args) {
  Value obj = zx_get(args, 0);
  if (py_absent(keys)) {
    return item(obj, zx_get(args, 1));
  }
  if (zx_length(keys) == 1) {
    return item(obj, zx_get(keys, 0));
  }
  Value found = zx_array();
  for (int i = 0; i < zx_length(keys); i++) {
    zx_set(found, i, item(obj, zx_get(keys, i)));
  }
  return py_tuple_from_array(found);
}

static Value itemgetter(Value context, Value args) {
  (void)context;
  if (!zx_length(args)) {
    py_throw("TypeError", "itemgetter expected at least one argument");
  }
  return zxv_bind(getitem, py_to_array(args));
}

static Value read_attrs(Value paths, Value args) {
  Value result = zx_array();
  for (int i = 0; i < zx_length(paths); i++) {
    Value parts = zx_get(paths, i), obj = zx_get(args, 0);
    for (int j = 0; j < zx_length(parts); j++) {
      Value key = zx_get(parts, j);
      obj = zxv_get(obj, key);
      if (zx_equal(obj, zx_undefined())) {
        py_throw_val("AttributeError", key);
      }
    }
    if (zx_length(paths) == 1) {
      return obj;
    }
    zx_set(result, i, obj);
  }
  return py_tuple_from_array(result);
}

static Value attrgetter(Value context, Value args) {
  (void)context;
  if (!zx_length(args)) {
    py_throw("TypeError", "attrgetter expected at least one argument");
  }
  Value paths = zx_array();
  for (int i = 0; i < zx_length(args); i++) {
    Value name = zx_get(args, i);
    if (!zxv_is_string(name)) {
      py_throw("TypeError", "attribute name must be a string");
    }
    zx_set(paths, i, zx_method(name, "split", "."));
  }
  return zxv_bind(read_attrs, paths);
}

static void zx_module_init(void) {
  zxv_export("attrgetter", zxv_bind(attrgetter, zx_null()),
             "(...names: string[]) => (obj: any) => any");
  zxv_export("lt", zxv_bind(arithmetic, zx(LESS)), "(a: number, b: number) => boolean");
  zxv_export("add", zxv_bind(arithmetic, zx(PLUS)), "(a: any, b: any) => any");
  zxv_export("sub", zxv_bind(arithmetic, zx(MINUS)),
             "(a: number, b: number) => number");
  zxv_export("mul", zxv_bind(arithmetic, zx(PRODUCT)),
             "(a: number, b: number) => number");
  zxv_export("truediv", zxv_bind(arithmetic, zx(DIVIDE)),
             "(a: number, b: number) => number");
  zxv_export("floordiv", zxv_bind(arithmetic, zx(FLOOR_DIVIDE)),
             "(a: number, b: number) => number");
  zxv_export("mod", zxv_bind(arithmetic, zx(REMAINDER)),
             "(a: number, b: number) => number");
  zxv_export("pow", zxv_bind(arithmetic, zx(POWER)),
             "(a: number, b: number) => number");
  zxv_export("neg", zxv_bind(arithmetic, zx(NEGATE)), "(a: number) => number");
  zxv_export("pos", zxv_bind(arithmetic, zx(POSITIVE)), "(a: number) => number");
  zxv_export("abs", zxv_bind(arithmetic, zx(ABSOLUTE)), "(a: number) => number");
  zxv_export("getitem", zxv_bind(getitem, zx_null()), "(obj: any, key: any) => any");
  zxv_export("itemgetter", zxv_bind(itemgetter, zx_null()),
             "(...keys: any[]) => (obj: any) => any");
}
