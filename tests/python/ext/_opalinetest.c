// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 The OpalineOS authors
/* _opalinetest: a C extension written as a third-party package would write one, built by
 * tools/build.py (build_test_extension) only from what OpalineOS installs: the headers in
 * /system/include/python3.14, libpython3.14.so and the flags of sysconfig. Installed in
 * /system/lib/python3.14/site-packages and imported by tests/python/smoke.py (stage E7.4). */
#define PY_SSIZE_T_CLEAN
#include <Python.h>

/* add(a, b): the sum of two ints that fit in a C long long */
static PyObject *opalinetest_add(PyObject *self, PyObject *args)
{
    long long a, b, sum;
    if (!PyArg_ParseTuple(args, "LL:add", &a, &b))
        return NULL;
    if (__builtin_add_overflow(a, b, &sum)) {
        PyErr_SetString(PyExc_OverflowError, "add: the sum does not fit in a C long long");
        return NULL;
    }
    return PyLong_FromLongLong(sum);
}

/* fail(): always raises ValueError */
static PyObject *opalinetest_fail(PyObject *self, PyObject *Py_UNUSED(ignored))
{
    PyErr_SetString(PyExc_ValueError, "_opalinetest.fail() was called");
    return NULL;
}

static PyMethodDef opalinetest_methods[] = {
    {"add", opalinetest_add, METH_VARARGS, "add(a, b) -> a + b, for ints that fit in a C long long."},
    {"fail", opalinetest_fail, METH_NOARGS, "fail() -> raises ValueError."},
    {NULL, NULL, 0, NULL},
};

static int opalinetest_exec(PyObject *module)
{
    if (PyModule_AddIntConstant(module, "ANSWER", 42) < 0)
        return -1;
    /* the version of the headers the module was compiled against */
    if (PyModule_AddStringConstant(module, "BUILT_WITH", PY_VERSION) < 0)
        return -1;
    return 0;
}

static PyModuleDef_Slot opalinetest_slots[] = {
    {Py_mod_exec, opalinetest_exec},
    {Py_mod_multiple_interpreters, Py_MOD_PER_INTERPRETER_GIL_SUPPORTED},
    {Py_mod_gil, Py_MOD_GIL_NOT_USED},
    {0, NULL},
};

static struct PyModuleDef opalinetest_module = {
    PyModuleDef_HEAD_INIT,
    .m_name = "_opalinetest",
    .m_doc = "A third-party-style C extension built against the installed CPython headers.",
    .m_size = 0,
    .m_methods = opalinetest_methods,
    .m_slots = opalinetest_slots,
};

PyMODINIT_FUNC PyInit__opalinetest(void)
{
    return PyModuleDef_Init(&opalinetest_module);
}
