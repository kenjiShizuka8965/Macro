"""Windows: runs a command inside a Job Object and writes what the job used, for counters.py (Windows has no
os.times() children and user code cannot read the CPU's PMU without a driver).

    python winjob.py OUT.json -- cmd args...      # exit code = the command's

The wrapper puts itself in the job first, so every process the command starts (zig build -> test programs) is in it
too. Recorded (no admin rights needed): CPU user / kernel seconds, CPU cycles (QueryProcessCycleTime summed over
every process the job ever held - reference cycles, not instructions), page faults, processes, I/O operations and
bytes, peak job and per-process memory. When the command has finished, anything it left running (a browser's helper
processes, a server) is ended with the job, so nothing outlives the job holding its output pipe open.
"""
import ctypes, ctypes.wintypes as wt, json, subprocess, sys, threading, time

k32 = ctypes.WinDLL("kernel32", use_last_error=True)
JobObjectBasicAndIoAccountingInformation, JobObjectExtendedLimitInformation, JobObjectBasicProcessIdList = 8, 9, 3
PROCESS_QUERY_LIMITED_INFORMATION = 0x1000


class IO_COUNTERS(ctypes.Structure):
    _fields_ = [(n, ctypes.c_ulonglong) for n in ("ReadOperationCount", "WriteOperationCount", "OtherOperationCount",
                                                    "ReadTransferCount", "WriteTransferCount", "OtherTransferCount")]


class BASIC_ACCOUNTING(ctypes.Structure):
    _fields_ = [("TotalUserTime", ctypes.c_longlong), ("TotalKernelTime", ctypes.c_longlong), ("ThisPeriodTotalUserTime", ctypes.c_longlong),
                ("ThisPeriodTotalKernelTime", ctypes.c_longlong), ("TotalPageFaultCount", wt.DWORD), ("TotalProcesses", wt.DWORD),
                ("ActiveProcesses", wt.DWORD), ("TotalTerminatedProcesses", wt.DWORD)]


class BASIC_AND_IO(ctypes.Structure):
    _fields_ = [("Basic", BASIC_ACCOUNTING), ("Io", IO_COUNTERS)]


class BASIC_LIMIT(ctypes.Structure):
    _fields_ = [("PerProcessUserTimeLimit", ctypes.c_longlong), ("PerJobUserTimeLimit", ctypes.c_longlong), ("LimitFlags", wt.DWORD),
                ("MinimumWorkingSetSize", ctypes.c_size_t), ("MaximumWorkingSetSize", ctypes.c_size_t), ("ActiveProcessLimit", wt.DWORD),
                ("Affinity", ctypes.c_size_t), ("PriorityClass", wt.DWORD), ("SchedulingClass", wt.DWORD)]


class EXTENDED_LIMIT(ctypes.Structure):
    _fields_ = [("BasicLimitInformation", BASIC_LIMIT), ("IoInfo", IO_COUNTERS), ("ProcessMemoryLimit", ctypes.c_size_t),
                ("JobMemoryLimit", ctypes.c_size_t), ("PeakProcessMemoryUsed", ctypes.c_size_t), ("PeakJobMemoryUsed", ctypes.c_size_t)]


k32.CreateJobObjectW.restype = wt.HANDLE
k32.CreateJobObjectW.argtypes = [ctypes.c_void_p, wt.LPCWSTR]
k32.OpenProcess.restype = wt.HANDLE
k32.OpenProcess.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.GetCurrentProcess.restype = wt.HANDLE
k32.AssignProcessToJobObject.argtypes = [wt.HANDLE, wt.HANDLE]
k32.QueryInformationJobObject.argtypes = [wt.HANDLE, ctypes.c_int, ctypes.c_void_p, wt.DWORD, ctypes.c_void_p]
k32.QueryProcessCycleTime.argtypes = [wt.HANDLE, ctypes.POINTER(ctypes.c_ulonglong)]
k32.CloseHandle.argtypes = [wt.HANDLE]
k32.TerminateJobObject.argtypes = [wt.HANDLE, wt.UINT]


def main():
    try:
        return measured()
    except _Ran as r:  # (the command ran; only the accounting failed)
        return r.code
    except Exception as e:  # never stop the job over the measurement: run the command plainly
        sep = sys.argv.index("--")
        code = subprocess.call(sys.argv[sep + 1:])
        try:
            json.dump({"winjob_missing": f"winjob failed: {e!r}"[:300]}, open(sys.argv[1], "w"))
        except OSError:
            pass
        return code


class _Ran(Exception):
    def __init__(self, code):
        self.code = code


def measured():
    sep = sys.argv.index("--")
    out_path, cmd = sys.argv[1], sys.argv[sep + 1:]
    job = k32.CreateJobObjectW(None, None)
    if not job or not k32.AssignProcessToJobObject(job, k32.GetCurrentProcess()):
        # (already in a job that forbids nesting: run plainly, report nothing)
        code = subprocess.call(cmd)
        json.dump({"winjob_missing": f"no job object (error {ctypes.get_last_error()})"}, open(out_path, "w"))
        return code
    handles, stop = {}, threading.Event()
    me = k32.GetCurrentProcessId()

    def watch():  # every process the job ever held, kept open so its cycles stay readable after it exits
        buf = (ctypes.c_ulonglong * 2050)()
        while True:
            if k32.QueryInformationJobObject(job, JobObjectBasicProcessIdList, ctypes.byref(buf), ctypes.sizeof(buf), None):
                count = ctypes.cast(buf, ctypes.POINTER(wt.DWORD))[1]
                for i in range(min(count, 2048)):
                    pid = buf[1 + i]
                    if pid not in handles and pid != me:
                        h = k32.OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, False, pid)
                        if h:
                            handles[pid] = h
            if stop.wait(0.05):
                break
    t = threading.Thread(target=watch, daemon=True)
    t.start()
    t0 = time.time()
    code = subprocess.call(cmd)
    try:
        return account(job, handles, stop, t, t0, out_path, code)
    except Exception as e:
        try:
            json.dump({"winjob_missing": f"accounting failed: {e!r}"[:300]}, open(out_path, "w"))
        except OSError:
            pass
        raise _Ran(code)


def account(job, handles, stop, t, t0, out_path, code):
    stop.set()
    t.join(2)
    acct, ext = BASIC_AND_IO(), EXTENDED_LIMIT()
    k32.QueryInformationJobObject(job, JobObjectBasicAndIoAccountingInformation, ctypes.byref(acct), ctypes.sizeof(acct), None)
    k32.QueryInformationJobObject(job, JobObjectExtendedLimitInformation, ctypes.byref(ext), ctypes.sizeof(ext), None)
    cycles = 0
    for h in handles.values():
        c = ctypes.c_ulonglong(0)
        if k32.QueryProcessCycleTime(h, ctypes.byref(c)):
            cycles += c.value
        k32.CloseHandle(h)
    stats = {"child_user_s": round(acct.Basic.TotalUserTime / 1e7, 3), "child_sys_s": round(acct.Basic.TotalKernelTime / 1e7, 3),
             "page_faults": acct.Basic.TotalPageFaultCount, "processes": acct.Basic.TotalProcesses,
             "io_read_ops": acct.Io.ReadOperationCount, "io_write_ops": acct.Io.WriteOperationCount,
             "io_read_mb": round(acct.Io.ReadTransferCount / 1e6, 2), "io_write_mb": round(acct.Io.WriteTransferCount / 1e6, 2),
             "peak_job_mb": round(ext.PeakJobMemoryUsed / 1e6, 1), "peak_process_mb": round(ext.PeakProcessMemoryUsed / 1e6, 1),
             "wall_job_s": round(time.time() - t0, 3)}
    if cycles:
        stats["ref_cycles"] = cycles  # (QueryProcessCycleTime: TSC-rate cycles while scheduled, not core clock cycles)
    with open(out_path, "w") as f:
        json.dump(stats, f)
    if acct.Basic.ActiveProcesses > 1: # leftovers besides this wrapper: end them all (this wrapper too, with `code`)
        sys.stdout.flush(), sys.stderr.flush()
        k32.TerminateJobObject(job, code & 0xFFFFFFFF)
    return code


if __name__ == "__main__":
    sys.exit(main())
