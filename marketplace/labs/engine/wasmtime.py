"""The part of the wasmtime package that tests/protocol/sim.py uses, on the
WebAssembly of the browser.

sim.py, the project's own host for three copies of the protocol, runs in the
lab without a change. In the browser there is no wasmtime; there is an engine
already, and this file gives it the same names.
"""
from js import BigInt, Object, Uint8Array, WebAssembly
from pyodide.ffi import create_proxy, to_js


class ValType:
    def __init__(self, name):
        self.name = name

    i32 = classmethod(lambda cls: cls("i32"))
    i64 = classmethod(lambda cls: cls("i64"))


class FuncType:
    def __init__(self, params, results):
        self.params, self.results = params, results


class Engine:
    pass


class Store:
    def __init__(self, engine):
        self.engine = engine


class Module:
    def __init__(self, js):
        self.js = js

    @classmethod
    def from_file(cls, engine, path):
        with open(path, "rb") as f:
            return cls(WebAssembly.Module.new(to_js(f.read())))


class Memory:
    def __init__(self, js):
        self.js = js

    def view(self):
        # Taken anew every time: growing the memory detaches the old buffer.
        return Uint8Array.new(self.js.buffer)

    def data_len(self, store):
        return self.js.buffer.byteLength

    def size(self, store):
        return self.data_len(store) // 65536

    def grow(self, store, pages):
        return self.js.grow(pages)

    def read(self, store, start, stop):
        return bytearray(self.view().subarray(start, stop).to_bytes())

    def write(self, store, data, start=0):
        self.view().set(to_js(bytes(data)), start)
        return len(data)


class Instance:
    def __init__(self, js):
        self.js = js

    def exports(self, store):
        def function(name):
            f = getattr(self.js.exports, name)
            return lambda store, *args: f(*args)
        return {"memory": Memory(self.js.exports.memory)} | {
            name: function(name) for name in Object.keys(self.js.exports) if name != "memory"}


class Linker:
    def __init__(self, engine):
        self.modules = {}

    def define_func(self, module, name, type_, function):
        wide = [p.name == "i64" for p in type_.params]

        def call(*args):
            return function(*(int(a) if w else a for a, w in zip(args, wide)))
        self.modules.setdefault(module, {})[name] = create_proxy(call)

    def instantiate(self, store, module):
        imports = to_js(self.modules, dict_converter=Object.fromEntries)
        return Instance(WebAssembly.Instance.new(module.js, imports))
