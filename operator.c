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

static const char *zero_division(int op, int real) {
  if (op == DIVIDE) {
    return real ? "float division by zero" : "division by zero";
  }
  if (op == FLOOR_DIVIDE) {
    return real ? "float floor division by zero" : "integer division or modulo by zero";
  }
  return real ? "float modulo by zero" : "integer modulo by zero";
}

static Value arithmetic(Value context, Value args) {
  int op = (int)zx_number(py_numeric_payload(context));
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
  if (!py_is_real(a) || (op < NEGATE && !py_is_real(b))) {
    py_throw("TypeError", "unsupported operand type");
  }
  int real = py_is_float(a) || (op < NEGATE && py_is_float(b));
  double x = zx_number(a), y = op < NEGATE ? zx_number(b) : 0, result;
  if ((op == DIVIDE || op == FLOOR_DIVIDE || op == REMAINDER) && y == 0) {
    py_throw("ZeroDivisionError", zero_division(op, real));
  }
  switch (op) {
  case PLUS:
    result = x + y;
    break;
  case MINUS:
    result = x - y;
    break;
  case PRODUCT:
    result = x * y;
    break;
  case DIVIDE:
    return py_float(context, x / y);
  case FLOOR_DIVIDE:
    result = floor(x / y);
    break;
  case REMAINDER:
    result = x - y * floor(x / y);
    break;
  case POWER:
    if (x == 0 && y < 0) {
      py_throw("ZeroDivisionError", "0.0 cannot be raised to a negative power");
    }
    result = pow(x, y);
    real = real || y < 0;
    break;
  case LESS:
    return zx_bool(x < y);
  case NEGATE:
    result = -x;
    break;
  case POSITIVE:
    return a;
  default:
    result = fabs(x);
  }
  return real ? py_float(context, result) : zx(result + 0.0);
}

static const struct {
  const char *name;
  int op;
} operations[] = {{"lt", LESS},       {"add", PLUS},       {"sub", MINUS},
                  {"mul", PRODUCT},   {"truediv", DIVIDE}, {"floordiv", FLOOR_DIVIDE},
                  {"mod", REMAINDER}, {"pow", POWER},      {"neg", NEGATE},
                  {"pos", POSITIVE},  {"abs", ABSOLUTE}};

static Value python_numeric(Value unused, Value args) {
  (void)unused;
  Value factory = zx_get(args, 0), result = zx_object();
  for (size_t i = 0; i < sizeof operations / sizeof *operations; i++) {
    zx_set(result, operations[i].name,
           zxv_bind(arithmetic, py_numeric_context(factory, zx(operations[i].op))));
  }
  return result;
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
  zxv_export("_python_numeric", zxv_bind(python_numeric, zx_undefined()),
             "(wrap: (value: number) => any) => any");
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
