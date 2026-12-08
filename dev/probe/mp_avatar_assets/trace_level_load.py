"""Use Frida to record asset opens and the game exit during a local level load."""

import argparse
from datetime import datetime
from pathlib import Path
import threading
import time

import frida


TRACE = r"""
const game = Process.getModuleByName("AI.exe");
let errors = 0;
const installed = new Set();
function location(address) {
    const module = Process.findModuleByAddress(address);
    if (module === null) return address.toString();
    return module.name + "+" + address.sub(module.base);
}
function details(kind, args, context) {
    send({ kind, args, frames: Thread.backtrace(context, Backtracer.ACCURATE).slice(0, 16).map(location) });
}
function hook(moduleName, name, onEnter) {
    const module = Process.findModuleByName(moduleName);
    if (module === null) return;
    const address = module.findExportByName(name);
    if (address === null || installed.has(address.toString())) return;
    installed.add(address.toString());
    Interceptor.attach(address, { onEnter });
}
for (const suffix of ["A", "W"]) {
    hook("KERNELBASE.dll", "CreateFile" + suffix, function (args) {
        let name;
        try {
            name = suffix === "W" ? args[0].readUtf16String() : args[0].readAnsiString();
        } catch (_) {
            return;
        }
        if (name && /ENG_ALIEN_NEST/i.test(name))
            send({ kind: "file", name, caller: location(this.returnAddress) });
    });
    hook("KERNELBASE.dll", "OutputDebugString" + suffix, function (args) {
        let message;
        try {
            message = suffix === "W" ? args[0].readUtf16String() : args[0].readAnsiString();
        } catch (_) {
            return;
        }
        if (message && /error|assert|fail|nest|resource/i.test(message))
            send({ kind: "debug", message: message.slice(0, 512) });
    });
}
hook("ntdll.dll", "RtlExitUserProcess", function (args) {
    details("exit", { status: args[0].toInt32() }, this.context);
});
hook("KERNELBASE.dll", "TerminateProcess", function (args) {
    details("terminate", { process: args[0].toString(), status: args[1].toInt32() }, this.context);
});
hook("KERNELBASE.dll", "RaiseFailFastException", function () {
    details("fail-fast", {}, this.context);
});
Process.setExceptionHandler(function (event) {
    if (errors++ < 24)
        details("exception", {
            type: event.type, address: location(event.address),
            memory: event.memory ? { operation: event.memory.operation, address: event.memory.address.toString() } : null,
        }, event.context);
    return false;
});
send({ kind: "attached", pid: Process.id, base: game.base.toString() });
"""


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("log", type=Path)
    parser.add_argument("--wait", type=float, default=180)
    args = parser.parse_args()
    done = threading.Event()
    device = frida.get_local_device()
    start = time.monotonic()
    session = None

    with args.log.open("x", encoding="utf-8", buffering=1) as log:
        def write(value):
            line = f"{datetime.now():%H:%M:%S.%f} {value}"
            print(line, file=log, flush=True)

        def detached(reason, crash):
            write(f"detached {reason}, crash={crash}")
            done.set()

        print("Waiting for AI.exe", flush=True)
        while time.monotonic() - start < args.wait:
            try:
                session = device.attach("AI.exe")
                break
            except frida.ProcessNotFoundError:
                time.sleep(0.5)
        if session is None:
            raise SystemExit("AI.exe did not start")
        session.on("detached", detached)
        script = session.create_script(TRACE)
        script.on("message", lambda message, data: write(message))
        script.load()
        print("Level-load trace attached", flush=True)
        try:
            done.wait(args.wait)
        finally:
            if not session.is_detached:
                session.detach()


if __name__ == "__main__":
    main()
