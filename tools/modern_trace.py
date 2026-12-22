#!/usr/bin/env python3
"""Modern Patch's (or the original's) own trace of a replay or a network race, on this PC, for
tools/replay_compare.py.

  python tools/modern_trace.py OUT.bin [--game D:/nfs3android/mpgame]

Starts the game's nfs3.exe under a small debugger (Win32 debug API, the 32-bit game from 64-bit
Python through WOW64) with one breakpoint at 0x4ae5b9, the end of the per-car step (0x4ae4c1, the
port's stepCar, where replay_trace.cpp takes its trace).  While a replay plays (settings'
replayMode 2) and the car just stepped is the local player's, it writes what the port writes --
"NFTR", version 1, 1 (a replay), the cars; then per step the race clock [0x7d3684] and each car's
13 words (+0x1c, +0x98, +0xa4, +0xd8, +0xe4) -- and notes the x87's control word there, which says
at what precision the race really runs (0x037f: 64 bits; 0x007f/0x027f: 24/53).  It stops writing
when the clock goes back (the replay going round again).  You start the replay in the game's
menus yourself; close the game to end.

A network race (playMode over 1, no replay) is written too, as player one's car is stepped on every
machine, as the port writes its own; the next race begins the file again.  Nothing is changed on disk but OUT.bin and OUT.cw.txt.
"""
import argparse
import collections
import ctypes
import ctypes.wintypes as wt
import os
import struct
import sys
import time

BREAK_AT = 0x4ae5b9
SETTINGS = 0x6fbb40
REPLAY_MODE, LOCAL_PLAYER, ENTRY_COUNT = SETTINGS + 0x1860, SETTINGS + 0x19b4, SETTINGS + 0x19d0
PLAY_MODE = SETTINGS + 0x1870
PLAYER_CARS, CARS, CAR_BYTES, CLOCK = 0x5efa48, 0x5e1120, 0x9ac, 0x7d3684

k32 = ctypes.WinDLL('kernel32', use_last_error=True)

DEBUG_ONLY_THIS_PROCESS = 0x2
DBG_CONTINUE, DBG_EXCEPTION_NOT_HANDLED = 0x00010002, 0x80010001
EXCEPTION_DEBUG_EVENT, CREATE_THREAD, CREATE_PROCESS, EXIT_THREAD, EXIT_PROCESS, LOAD_DLL = 1, 2, 3, 4, 5, 6
STATUS_BREAKPOINT, STATUS_SINGLE_STEP = 0x80000003, 0x80000004
STATUS_WX86_BREAKPOINT, STATUS_WX86_SINGLE_STEP = 0x4000001F, 0x4000001E
THREAD_ALL_ACCESS = 0x1FFFFF
WOW64_CONTEXT_ALL = 0x10000 | 0x1 | 0x2 | 0x8  # i386: control, integer, floating point


class STARTUPINFO(ctypes.Structure):
    _fields_ = [('cb', wt.DWORD), ('lpReserved', wt.LPWSTR), ('lpDesktop', wt.LPWSTR), ('lpTitle', wt.LPWSTR),
                ('dwX', wt.DWORD), ('dwY', wt.DWORD), ('dwXSize', wt.DWORD), ('dwYSize', wt.DWORD),
                ('dwXCountChars', wt.DWORD), ('dwYCountChars', wt.DWORD), ('dwFillAttribute', wt.DWORD),
                ('dwFlags', wt.DWORD), ('wShowWindow', wt.WORD), ('cbReserved2', wt.WORD),
                ('lpReserved2', ctypes.c_void_p), ('hStdInput', wt.HANDLE), ('hStdOutput', wt.HANDLE),
                ('hStdError', wt.HANDLE)]


class PROCESS_INFORMATION(ctypes.Structure):
    _fields_ = [('hProcess', wt.HANDLE), ('hThread', wt.HANDLE), ('dwProcessId', wt.DWORD), ('dwThreadId', wt.DWORD)]


class EXCEPTION_RECORD(ctypes.Structure):
    pass


EXCEPTION_RECORD._fields_ = [('ExceptionCode', wt.DWORD), ('ExceptionFlags', wt.DWORD),
                             ('ExceptionRecord', ctypes.c_void_p), ('ExceptionAddress', ctypes.c_void_p),
                             ('NumberParameters', wt.DWORD), ('ExceptionInformation', ctypes.c_size_t * 15)]


class EXCEPTION_DEBUG_INFO(ctypes.Structure):
    _fields_ = [('ExceptionRecord', EXCEPTION_RECORD), ('dwFirstChance', wt.DWORD)]


class CREATE_PROCESS_DEBUG_INFO(ctypes.Structure):
    _fields_ = [('hFile', wt.HANDLE), ('hProcess', wt.HANDLE), ('hThread', wt.HANDLE), ('lpBaseOfImage', ctypes.c_void_p),
                ('dwDebugInfoFileOffset', wt.DWORD), ('nDebugInfoSize', wt.DWORD), ('lpThreadLocalBase', ctypes.c_void_p),
                ('lpStartAddress', ctypes.c_void_p), ('lpImageName', ctypes.c_void_p), ('fUnicode', wt.WORD)]


class LOAD_DLL_DEBUG_INFO(ctypes.Structure):
    _fields_ = [('hFile', wt.HANDLE), ('lpBaseOfDll', ctypes.c_void_p), ('dwDebugInfoFileOffset', wt.DWORD),
                ('nDebugInfoSize', wt.DWORD), ('lpImageName', ctypes.c_void_p), ('fUnicode', wt.WORD)]


class DEBUG_EVENT_UNION(ctypes.Union):
    _fields_ = [('Exception', EXCEPTION_DEBUG_INFO), ('CreateProcessInfo', CREATE_PROCESS_DEBUG_INFO),
                ('LoadDll', LOAD_DLL_DEBUG_INFO), ('raw', ctypes.c_byte * 160)]


class DEBUG_EVENT(ctypes.Structure):
    _fields_ = [('dwDebugEventCode', wt.DWORD), ('dwProcessId', wt.DWORD), ('dwThreadId', wt.DWORD),
                ('u', DEBUG_EVENT_UNION)]


class WOW64_FLOATING_SAVE_AREA(ctypes.Structure):
    _fields_ = [('ControlWord', wt.DWORD), ('StatusWord', wt.DWORD), ('TagWord', wt.DWORD), ('ErrorOffset', wt.DWORD),
                ('ErrorSelector', wt.DWORD), ('DataOffset', wt.DWORD), ('DataSelector', wt.DWORD),
                ('RegisterArea', ctypes.c_byte * 80), ('Cr0NpxState', wt.DWORD)]


class WOW64_CONTEXT(ctypes.Structure):
    _fields_ = [('ContextFlags', wt.DWORD), ('Dr0', wt.DWORD), ('Dr1', wt.DWORD), ('Dr2', wt.DWORD), ('Dr3', wt.DWORD),
                ('Dr6', wt.DWORD), ('Dr7', wt.DWORD), ('FloatSave', WOW64_FLOATING_SAVE_AREA),
                ('SegGs', wt.DWORD), ('SegFs', wt.DWORD), ('SegEs', wt.DWORD), ('SegDs', wt.DWORD),
                ('Edi', wt.DWORD), ('Esi', wt.DWORD), ('Ebx', wt.DWORD), ('Edx', wt.DWORD), ('Ecx', wt.DWORD),
                ('Eax', wt.DWORD), ('Ebp', wt.DWORD), ('Eip', wt.DWORD), ('SegCs', wt.DWORD), ('EFlags', wt.DWORD),
                ('Esp', wt.DWORD), ('SegSs', wt.DWORD), ('ExtendedRegisters', ctypes.c_byte * 512)]


k32.CreateProcessW.argtypes = [wt.LPCWSTR, wt.LPWSTR, ctypes.c_void_p, ctypes.c_void_p, wt.BOOL, wt.DWORD,
                               ctypes.c_void_p, wt.LPCWSTR, ctypes.POINTER(STARTUPINFO), ctypes.POINTER(PROCESS_INFORMATION)]
k32.WaitForDebugEvent.argtypes = [ctypes.POINTER(DEBUG_EVENT), wt.DWORD]
k32.ContinueDebugEvent.argtypes = [wt.DWORD, wt.DWORD, wt.DWORD]
k32.ReadProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
k32.WriteProcessMemory.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_void_p, ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
k32.VirtualProtectEx.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_size_t, wt.DWORD, ctypes.POINTER(wt.DWORD)]
k32.FlushInstructionCache.argtypes = [wt.HANDLE, ctypes.c_void_p, ctypes.c_size_t]
k32.OpenThread.restype = wt.HANDLE
k32.OpenThread.argtypes = [wt.DWORD, wt.BOOL, wt.DWORD]
k32.Wow64GetThreadContext.argtypes = [wt.HANDLE, ctypes.POINTER(WOW64_CONTEXT)]
k32.Wow64SetThreadContext.argtypes = [wt.HANDLE, ctypes.POINTER(WOW64_CONTEXT)]
k32.CloseHandle.argtypes = [wt.HANDLE]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('out')
    ap.add_argument('--game', default='D:/nfs3android/mpgame')
    ap.add_argument('--watch', type=lambda s: int(s, 0), help='log the writes to this dword (eip, value)')
    ap.add_argument('--watch-count', type=int, default=200)
    args = ap.parse_args()
    exe = os.path.join(args.game, 'nfs3.exe')

    si = STARTUPINFO()
    si.cb = ctypes.sizeof(si)
    pi = PROCESS_INFORMATION()
    if not k32.CreateProcessW(exe, None, None, None, False, DEBUG_ONLY_THIS_PROCESS, None, args.game,
                              ctypes.byref(si), ctypes.byref(pi)):
        sys.exit('cannot start %s: error %d' % (exe, ctypes.get_last_error()))
    process = pi.hProcess
    print('started', exe, 'pid', pi.dwProcessId, '- start the replay or the network race in the game; close the game to finish')

    def read(address, size):
        buf = ctypes.create_string_buffer(size)
        got = ctypes.c_size_t()
        if not k32.ReadProcessMemory(process, ctypes.c_void_p(address), buf, size, ctypes.byref(got)):
            raise OSError('read %#x: %d' % (address, ctypes.get_last_error()))
        return buf.raw

    def u32(address):
        return struct.unpack('<I', read(address, 4))[0]

    def write(address, data):
        old = wt.DWORD()
        k32.VirtualProtectEx(process, ctypes.c_void_p(address), len(data), 0x40, ctypes.byref(old))
        got = ctypes.c_size_t()
        ok = k32.WriteProcessMemory(process, ctypes.c_void_p(address), data, len(data), ctypes.byref(got))
        k32.VirtualProtectEx(process, ctypes.c_void_p(address), len(data), old.value, ctypes.byref(old))
        k32.FlushInstructionCache(process, ctypes.c_void_p(address), len(data))
        if not ok:
            raise OSError('write %#x: %d' % (address, ctypes.get_last_error()))

    original = None
    armed = False
    threads = {}
    out = None
    steps = 0
    last_clock = 0
    finished = False
    words = collections.Counter()
    cw_log = open(args.out + '.cw.txt', 'w')
    stepping = set()  # threads single-stepping past the breakpoint

    def thread_handle(tid):
        if tid not in threads:
            threads[tid] = k32.OpenThread(THREAD_ALL_ACCESS, False, tid)
        return threads[tid]

    watch_log = open(args.out + '.watch.txt', 'w') if args.watch else None
    watched = [0]

    def arm_watch(tid):
        # Dr0 = the dword, Dr7: local enable 0, break on writes (01), 4 bytes (11)
        if not args.watch:
            return
        h = thread_handle(tid)
        ctx = WOW64_CONTEXT()
        ctx.ContextFlags = 0x10000 | 0x10
        k32.Wow64GetThreadContext(h, ctypes.byref(ctx))
        ctx.Dr0 = args.watch
        ctx.Dr7 = (ctx.Dr7 & ~0x000F0003) | 0x1 | (0x1 << 16) | (0x3 << 18)
        k32.Wow64SetThreadContext(h, ctypes.byref(ctx))

    ev = DEBUG_EVENT()
    began = time.time()
    while True:
        if not k32.WaitForDebugEvent(ctypes.byref(ev), 1000):
            continue
        code = ev.dwDebugEventCode
        status = DBG_CONTINUE
        if code == CREATE_PROCESS:
            if ev.u.CreateProcessInfo.hFile:
                k32.CloseHandle(ev.u.CreateProcessInfo.hFile)
        elif code == CREATE_THREAD:
            arm_watch(ev.dwThreadId)
        elif code == LOAD_DLL:
            if ev.u.LoadDll.hFile:
                k32.CloseHandle(ev.u.LoadDll.hFile)
        elif code == EXIT_PROCESS:
            break
        elif code == EXCEPTION_DEBUG_EVENT:
            rec = ev.u.Exception.ExceptionRecord
            ex = rec.ExceptionCode
            where = rec.ExceptionAddress or 0
            if ex in (STATUS_BREAKPOINT, STATUS_WX86_BREAKPOINT) and not armed and where != BREAK_AT:
                # the loader's breakpoints: the image is mapped, set ours
                original = read(BREAK_AT, 1)
                write(BREAK_AT, b'\xcc')
                armed = True
                arm_watch(ev.dwThreadId)
                print('breakpoint set at %#x (was %02x)' % (BREAK_AT, original[0]))
            elif ex == STATUS_WX86_BREAKPOINT and where == BREAK_AT:
                h = thread_handle(ev.dwThreadId)
                ctx = WOW64_CONTEXT()
                ctx.ContextFlags = WOW64_CONTEXT_ALL
                k32.Wow64GetThreadContext(h, ctypes.byref(ctx))
                car = u32(ctx.Ebp - 8)
                replay = u32(REPLAY_MODE) == 2
                network = not replay and 1 < u32(PLAY_MODE) <= 4
                player = 0 if network else u32(LOCAL_PLAYER)
                if (not finished and (replay or network) and player < 16 and car == u32(PLAYER_CARS + player * 4)):
                    clock = u32(CLOCK)
                    if network and out is not None and clock < last_clock:
                        out.close()
                        print('another race: the file begun again, %d steps dropped' % steps)
                        out, steps = None, 0
                        words.clear()
                    if out is not None and clock < last_clock:
                        finished = True
                        out.close()
                        print('the replay went round again: %d steps written' % steps)
                    else:
                        if out is None:
                            cars = u32(ENTRY_COUNT)
                            out = open(args.out, 'wb')
                            out.write(struct.pack('<4I', 0x5254464e, 1, 1 if replay else 0, cars))
                            print('writing', args.out, cars, 'cars')
                        last_clock = clock
                        rec_bytes = [struct.pack('<I', clock)]
                        cars = u32(ENTRY_COUNT)
                        for i in range(min(cars, 16)):
                            c = CARS + i * CAR_BYTES
                            rec_bytes += [read(c + 0x1c, 4), read(c + 0x98, 12), read(c + 0xa4, 12),
                                          read(c + 0xd8, 12), read(c + 0xe4, 12)]
                        out.write(b''.join(rec_bytes))
                        if steps == 0:
                            # every car's whole record at the first step, as replay_trace.cpp dumps it
                            with open(args.out + '.cars.bin', 'wb') as dump:
                                dump.write(struct.pack('<4I', 0x5352434e, 1, cars, CAR_BYTES))
                                for i in range(min(cars, 16)):
                                    dump.write(read(CARS + i * CAR_BYTES, CAR_BYTES))
                        cw = ctx.FloatSave.ControlWord & 0xffff
                        words[cw] += 1
                        if steps < 5 or words[cw] == 1:
                            cw_log.write('step %d clock %d control word %#06x\n' % (steps, clock, cw))
                            cw_log.flush()
                        steps += 1
                        if steps % 640 == 0:
                            out.flush()
                            print('%d steps, control words %s' % (steps, {hex(k): v for k, v in words.items()}))
                # step back over the int3, run the real byte once, then put the int3 back
                write(BREAK_AT, original)
                ctx.Eip = BREAK_AT
                ctx.EFlags |= 0x100
                k32.Wow64SetThreadContext(h, ctypes.byref(ctx))
                stepping.add(ev.dwThreadId)
            elif ex in (STATUS_WX86_SINGLE_STEP, STATUS_SINGLE_STEP) and ev.dwThreadId not in stepping and args.watch:
                # the watched dword was written: the instruction after the write, the value
                h = thread_handle(ev.dwThreadId)
                ctx = WOW64_CONTEXT()
                ctx.ContextFlags = WOW64_CONTEXT_ALL | 0x10
                k32.Wow64GetThreadContext(h, ctypes.byref(ctx))
                if watched[0] < args.watch_count:
                    value = struct.unpack('<f', read(args.watch, 4))[0]
                    watch_log.write('write %d: eip %#x value %.9g (%08x) clock %d replayMode %d cw %#06x\n' % (
                        watched[0], ctx.Eip, value, u32(args.watch), u32(CLOCK), u32(REPLAY_MODE),
                        ctx.FloatSave.ControlWord & 0xffff))
                    watch_log.flush()
                watched[0] += 1
                ctx.Dr6 = 0
                k32.Wow64SetThreadContext(h, ctypes.byref(ctx))
            elif ex in (STATUS_WX86_SINGLE_STEP, STATUS_SINGLE_STEP) and ev.dwThreadId in stepping:
                stepping.discard(ev.dwThreadId)
                write(BREAK_AT, b'\xcc')
            elif ex in (STATUS_BREAKPOINT, STATUS_WX86_BREAKPOINT):
                pass  # another breakpoint of the system's
            else:
                status = DBG_EXCEPTION_NOT_HANDLED
        k32.ContinueDebugEvent(ev.dwProcessId, ev.dwThreadId, status)
    if out is not None and not out.closed:
        out.close()
    cw_log.write('control words over %d steps: %s\n' % (steps, {hex(k): v for k, v in words.items()}))
    cw_log.close()
    print('game closed; %d steps written; control words: %s' % (steps, {hex(k): v for k, v in words.items()}))


if __name__ == '__main__':
    main()
