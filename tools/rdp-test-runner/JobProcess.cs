using System;
using System.Collections;
using System.Collections.Generic;
using System.ComponentModel;
using System.IO;
using System.Runtime.InteropServices;
using System.Text;
using System.Threading;
using Microsoft.Win32.SafeHandles;

namespace RdpTest
{
    // The worker owns a private, unnamed job until all descendants have exited.
    public sealed class JobProcess : IDisposable
    {
        private readonly SafeFileHandle job;
        private SafeFileHandle process;
        public int RootProcessId { get; private set; }

        private JobProcess(SafeFileHandle jobHandle)
        {
            job = jobHandle;
        }

        public static JobProcess Start(string executable, string[] arguments, string workingDirectory,
                                       IDictionary environment, string stdoutPath, string stderrPath)
        {
            if (!Path.IsPathRooted(executable) || !Path.IsPathRooted(workingDirectory) ||
                !Path.IsPathRooted(stdoutPath) || !Path.IsPathRooted(stderrPath))
                throw new ArgumentException("Expected absolute executable, working directory and log paths.");
            executable = Path.GetFullPath(executable);
            if (!String.Equals(Path.GetExtension(executable), ".exe", StringComparison.OrdinalIgnoreCase))
                throw new ArgumentException("Expected an executable with the .exe extension.");
            StringBuilder command = new StringBuilder();
            AppendArgument(command, executable);
            foreach (string argument in arguments)
            {
                command.Append(' ');
                AppendArgument(command, argument);
            }
            string environmentBlock = GetEnvironmentBlock(environment);

            SafeFileHandle handle = Native.CreateJobObjectW(IntPtr.Zero, null);
            if (handle.IsInvalid) throw Native.Error("CreateJobObject");
            JobProcess run = new JobProcess(handle);
            try
            {
                Native.ExtendedLimits limits = new Native.ExtendedLimits();
                limits.Basic.Flags = 0x2000; // JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE
                if (!Native.SetInformationJobObject(handle, 9, ref limits, Marshal.SizeOf(limits)))
                    throw Native.Error("SetInformationJobObject(KILL_ON_JOB_CLOSE)");
                run.Launch(executable, command, workingDirectory, environmentBlock, stdoutPath, stderrPath);
                return run;
            }
            catch
            {
                run.Dispose();
                throw;
            }
        }

        private void Launch(string executable, StringBuilder command, string workingDirectory,
                            string environment, string stdoutPath, string stderrPath)
        {
            using (SafeFileHandle stdin = OpenStream("NUL", true))
            using (SafeFileHandle stdout = OpenStream(stdoutPath, false))
            using (SafeFileHandle stderr = OpenStream(stderrPath, false))
            using (StartupAttributes attributes = new StartupAttributes())
            {
                Native.StartupInfoEx startup = new Native.StartupInfoEx();
                startup.Info.Size = Marshal.SizeOf(startup);
                startup.Info.Flags = 0x100; // STARTF_USESTDHANDLES. Let GUI applications show their own windows.
                startup.Info.Input = stdin.DangerousGetHandle();
                startup.Info.Output = stdout.DangerousGetHandle();
                startup.Info.Error = stderr.DangerousGetHandle();
                attributes.Add(0x20002, startup.Info.Input, startup.Info.Output, startup.Info.Error);
                // Assign the job as part of creation. Even a worker crash between CreateProcess
                // and ResumeThread cannot leave an unowned suspended process on the desktop.
                attributes.Add(0x2000d, job.DangerousGetHandle());
                startup.Attributes = attributes.List;
                const uint flags = 0x00080000 | 0x400 | 0x4 | 0x08000000;
                // EXTENDED_STARTUPINFO_PRESENT, UNICODE_ENVIRONMENT, SUSPENDED, NO_WINDOW (console).
                Native.ProcessInfo info;
                IntPtr block = Marshal.StringToHGlobalUni(environment);
                try
                {
                    if (!Native.CreateProcessW(executable, command, IntPtr.Zero, IntPtr.Zero, true,
                                               flags, block, workingDirectory, ref startup, out info))
                        throw Native.Error("CreateProcess(" + executable + ")");
                }
                finally { Marshal.FreeHGlobal(block); }
                process = new SafeFileHandle(info.Process, true);
                RootProcessId = info.ProcessId;
                using (SafeFileHandle thread = new SafeFileHandle(info.Thread, true))
                {
                    if (Native.ResumeThread(thread) == UInt32.MaxValue)
                    {
                        Exception error = Native.Error("ResumeThread");
                        TerminateAndWait(1);
                        throw error;
                    }
                }
            }
        }

        // Encode one argv element using the Microsoft C runtime quoting rules. No shell participates.
        private static void AppendArgument(StringBuilder line, string value)
        {
            if (value == null || value.IndexOf('\0') >= 0)
                throw new ArgumentException("An argument contains NUL or is null.");
            line.Append('"');
            int slashes = 0;
            foreach (char c in value)
            {
                if (c == '\\') { slashes++; continue; }
                line.Append('\\', c == '"' ? slashes * 2 + 1 : slashes);
                line.Append(c);
                slashes = 0;
            }
            line.Append('\\', slashes * 2).Append('"');
        }

        private static string GetEnvironmentBlock(IDictionary overrides)
        {
            SortedDictionary<string, string> entries =
                new SortedDictionary<string, string>(StringComparer.OrdinalIgnoreCase);
            foreach (DictionaryEntry item in Environment.GetEnvironmentVariables())
                entries[(string)item.Key] = (string)item.Value;
            foreach (DictionaryEntry item in overrides)
            {
                string key = item.Key as string;
                string value = item.Value as string;
                if (String.IsNullOrEmpty(key) || key.IndexOfAny(new char[] { '=', '\0' }) >= 0 ||
                    value == null || value.IndexOf('\0') >= 0)
                    throw new ArgumentException("Invalid process environment name or value.");
                entries[key] = value;
            }
            StringBuilder block = new StringBuilder();
            foreach (KeyValuePair<string, string> entry in entries)
                block.Append(entry.Key).Append('=').Append(entry.Value).Append('\0');
            return block.Append('\0').ToString();
        }

        private static SafeFileHandle OpenStream(string path, bool input)
        {
            Native.SecurityAttributes attributes = new Native.SecurityAttributes();
            attributes.Size = Marshal.SizeOf(attributes);
            attributes.Inherit = true;
            SafeFileHandle file = Native.CreateFileW(path, input ? 0x80000000u : 0x40000000u,
                input ? 3u : 1u, ref attributes, input ? 3u : 1u, 0x80, IntPtr.Zero);
            if (file.IsInvalid) throw Native.Error("Open standard stream " + path);
            return file;
        }

        public uint ActiveProcesses
        {
            get
            {
                Native.Accounting info;
                if (!Native.QueryInformationJobObject(job, 1, out info, Marshal.SizeOf(typeof(Native.Accounting)), IntPtr.Zero))
                    throw Native.Error("QueryInformationJobObject(BasicAccountingInformation)");
                return info.ActiveProcesses;
            }
        }

        public int ExitCode
        {
            get
            {
                // Job accounting may reach zero just before the root handle is signalled.
                // A live job must still allow a nonblocking query of an already-exited root.
                uint wait = Native.WaitForSingleObject(process, ActiveProcesses == 0 ? UInt32.MaxValue : 0);
                if (wait == 258) throw new InvalidOperationException("The root process is still running.");
                if (wait != 0) throw Native.Error("WaitForSingleObject(root process)");
                int code;
                if (!Native.GetExitCodeProcess(process, out code)) throw Native.Error("GetExitCodeProcess");
                return code;
            }
        }

        public void TerminateAndWait(uint exitCode)
        {
            if (!Native.TerminateJobObject(job, exitCode)) throw Native.Error("TerminateJobObject");
            while (ActiveProcesses != 0) Thread.Sleep(20);
            if (Native.WaitForSingleObject(process, UInt32.MaxValue) != 0)
                throw Native.Error("WaitForSingleObject(terminated root process)");
        }

        public void Dispose()
        {
            job.Dispose();
            if (process != null) process.Dispose();
        }
    }

    internal sealed class StartupAttributes : IDisposable
    {
        private readonly List<IntPtr> values = new List<IntPtr>();
        internal readonly IntPtr List;

        internal StartupAttributes()
        {
            IntPtr bytes = IntPtr.Zero;
            Native.InitializeProcThreadAttributeList(IntPtr.Zero, 2, 0, ref bytes);
            if (bytes == IntPtr.Zero) throw Native.Error("Size startup attribute list");
            List = Marshal.AllocHGlobal(bytes);
            if (!Native.InitializeProcThreadAttributeList(List, 2, 0, ref bytes))
            {
                Exception error = Native.Error("InitializeProcThreadAttributeList");
                Marshal.FreeHGlobal(List);
                throw error;
            }
        }

        internal void Add(int attribute, params IntPtr[] handles)
        {
            int bytes = handles.Length * IntPtr.Size;
            IntPtr value = Marshal.AllocHGlobal(bytes);
            values.Add(value);
            Marshal.Copy(handles, 0, value, handles.Length);
            if (!Native.UpdateProcThreadAttribute(List, 0, (IntPtr)attribute, value, (IntPtr)bytes, IntPtr.Zero, IntPtr.Zero))
                throw Native.Error("UpdateProcThreadAttribute(" + attribute.ToString("X") + ")");
        }

        public void Dispose()
        {
            Native.DeleteProcThreadAttributeList(List);
            foreach (IntPtr value in values) Marshal.FreeHGlobal(value);
            Marshal.FreeHGlobal(List);
        }
    }

    internal static class Native
    {
        internal static Exception Error(string operation)
        {
            int code = Marshal.GetLastWin32Error();
            return new Win32Exception(code, operation + ": " + new Win32Exception(code).Message);
        }

        [StructLayout(LayoutKind.Sequential)]
        internal struct Accounting
        {
            internal long TotalUser, TotalKernel, PeriodUser, PeriodKernel;
            internal uint PageFaults, TotalProcesses, ActiveProcesses, TerminatedProcesses;
        }
        [StructLayout(LayoutKind.Sequential)]
        internal struct BasicLimits
        {
            internal long ProcessTime, JobTime;
            internal uint Flags;
            internal UIntPtr MinWorkingSet, MaxWorkingSet;
            internal uint ActiveProcessLimit;
            internal UIntPtr Affinity;
            internal uint PriorityClass, SchedulingClass;
        }
        [StructLayout(LayoutKind.Sequential)]
        internal struct ExtendedLimits
        {
            internal BasicLimits Basic;
            internal ulong ReadCalls, WriteCalls, OtherCalls, ReadBytes, WriteBytes, OtherBytes;
            internal UIntPtr ProcessMemory, JobMemory, PeakProcessMemory, PeakJobMemory;
        }
        [StructLayout(LayoutKind.Sequential)]
        internal struct SecurityAttributes
        {
            internal int Size;
            internal IntPtr Descriptor;
            internal bool Inherit;
        }
        [StructLayout(LayoutKind.Sequential)]
        internal struct StartupInfo
        {
            internal int Size;
            internal IntPtr Reserved, Desktop, Title;
            internal uint X, Y, Width, Height, Columns, Rows, FillAttribute, Flags;
            internal ushort ShowWindow, ReservedSize;
            internal IntPtr ReservedBytes, Input, Output, Error;
        }
        [StructLayout(LayoutKind.Sequential)]
        internal struct StartupInfoEx
        {
            internal StartupInfo Info;
            internal IntPtr Attributes;
        }
        [StructLayout(LayoutKind.Sequential)]
        internal struct ProcessInfo
        {
            internal IntPtr Process, Thread;
            internal int ProcessId, ThreadId;
        }

        [DllImport("kernel32", SetLastError = true, ExactSpelling = true, CharSet = CharSet.Unicode)]
        internal static extern SafeFileHandle CreateJobObjectW(IntPtr attributes, string name);
        [DllImport("kernel32", SetLastError = true)]
        internal static extern bool SetInformationJobObject(SafeFileHandle job, int kind, ref ExtendedLimits limits, int bytes);
        [DllImport("kernel32", SetLastError = true)]
        internal static extern bool QueryInformationJobObject(SafeFileHandle job, int kind, out Accounting info, int bytes, IntPtr returned);
        [DllImport("kernel32", SetLastError = true)]
        internal static extern bool TerminateJobObject(SafeFileHandle job, uint code);
        [DllImport("kernel32", SetLastError = true, ExactSpelling = true, CharSet = CharSet.Unicode)]
        internal static extern SafeFileHandle CreateFileW(string file, uint access, uint share, ref SecurityAttributes attributes,
                                                         uint disposition, uint flags, IntPtr template);
        [DllImport("kernel32", SetLastError = true, ExactSpelling = true, CharSet = CharSet.Unicode)]
        internal static extern bool CreateProcessW(string executable, StringBuilder command, IntPtr processAttributes,
            IntPtr threadAttributes, bool inheritHandles, uint flags, IntPtr environment, string directory,
            ref StartupInfoEx startup, out ProcessInfo info);
        [DllImport("kernel32", SetLastError = true)]
        internal static extern uint ResumeThread(SafeFileHandle thread);
        [DllImport("kernel32", SetLastError = true)]
        internal static extern uint WaitForSingleObject(SafeFileHandle handle, uint timeout);
        [DllImport("kernel32", SetLastError = true)]
        internal static extern bool GetExitCodeProcess(SafeFileHandle process, out int code);
        [DllImport("kernel32", SetLastError = true)]
        internal static extern bool InitializeProcThreadAttributeList(IntPtr list, int count, uint flags, ref IntPtr bytes);
        [DllImport("kernel32", SetLastError = true)]
        internal static extern bool UpdateProcThreadAttribute(IntPtr list, uint flags, IntPtr attribute, IntPtr value,
            IntPtr bytes, IntPtr previous, IntPtr returned);
        [DllImport("kernel32")]
        internal static extern void DeleteProcThreadAttributeList(IntPtr list);
    }
}
