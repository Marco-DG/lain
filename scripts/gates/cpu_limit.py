"""run(cmd, cpu, ...): subprocess.run with a limit in CPU seconds, for the gates.

A wall-clock limit measures the machine: beside other jobs a program takes four times its own time
and reads as one that hangs. The wall backstop, at five times the CPU limit, still stops one that
waits without computing (judge_gate.sh's lim() is the same for the shell gates). Past either limit
it raises subprocess.TimeoutExpired, as `timeout=` does."""
import signal
import subprocess


def run(cmd, cpu, **kw):
    r = subprocess.run(["prlimit", "--cpu=%d" % cpu, "--"] + list(cmd), timeout=5 * cpu, **kw)
    if r.returncode in (-signal.SIGXCPU, -signal.SIGKILL):
        raise subprocess.TimeoutExpired(cmd, cpu)
    return r
